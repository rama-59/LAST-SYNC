#include "ClientSettingsSerializer.h"

#include "ClientSettings.h"
#include "HKClientRuntime/Network/Lobby/LobbyClient.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/JsonStoreSupport.h"
#include "12-Network/Address/SocketAddressUtility.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <array>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <limits>

namespace
{
    constexpr std::uint32_t SETTINGS_VERSION = 1;
    constexpr std::uint32_t PROFILE_SETTINGS_VERSION = 2;

    // 設定値として使う正の整数を読み取ります。
    // トークン全体を数値へ変換し、負数・ゼロ・上限超過・末尾の余分な文字を拒否します。
    bool ReadNumber(std::istream& _input, std::uint32_t _maximum, std::uint32_t& _value)
    {
        std::string token;
        if (!(_input >> token))
        {
            return false;
        }
        const auto result = std::from_chars(token.data(), token.data() + token.size(), _value);
        return result.ec == std::errc{} && result.ptr == token.data() + token.size()
            && _value > 0 && _value <= _maximum;
    }

    /**
     * @brief 読み込んだクライアント設定が利用可能か確認します。
     * @details 接続先候補が1件以上あり、ポート番号が0以外であることを確認します。
     * @param[in] _settings 検証する設定です。
     * @return 利用可能な場合はtrueを返します。
     */
    bool IsValidSettings(const ClientSettings& _settings)
    {
        return !_settings.GetServerHosts().empty() && _settings.m_serverPort != 0
            && LobbyClient::IsAllowedUrl(_settings.m_lobbyUrl);
    }

    void SetProfile(ClientConnectionProfiles& _profiles,
        ClientConnectionProfileId _id, const ClientSettings& _settings)
    {
        ClientConnectionProfile* profile = _profiles.Find(_id);
        if (profile == nullptr)
        {
            return;
        }
        profile->m_settings = _settings;
        profile->m_isConfigured = IsValidSettings(_settings);
    }

    bool IsLoopbackHost(const std::string& _host)
    {
        std::string host = StripEndpointBrackets(_host);
        std::transform(host.begin(), host.end(), host.begin(), [](unsigned char _character)
        {
            return static_cast<char>(std::tolower(_character));
        });
        if (host == "localhost" || host == "localhost.")
        {
            return true;
        }

        // DNSの応答を待たず、数値で同一PCと分かる範囲だけを分類します。
        IN_ADDR ipv4{};
        if (inet_pton(AF_INET, host.c_str(), &ipv4) == 1)
        {
            return ipv4.S_un.S_un_b.s_b1 == 127;
        }
        IN6_ADDR ipv6{};
        if (inet_pton(AF_INET6, host.c_str(), &ipv6) != 1)
        {
            return false;
        }
        if (IN6_IS_ADDR_LOOPBACK(&ipv6))
        {
            return true;
        }
        return IN6_IS_ADDR_V4MAPPED(&ipv6) && ipv6.u.Byte[12] == 127;
    }

    bool IsSamePcSettings(const ClientSettings& _settings)
    {
        const std::vector<std::string> hosts = _settings.GetServerHosts();
        if (hosts.empty())
        {
            return false;
        }
        for (const std::string& host : hosts)
        {
            if (!IsLoopbackHost(host))
            {
                return false;
            }
        }
        return true;
    }
}

/**
 * @brief クライアント接続設定を読み込みます。
 * @details 形式とバージョンを確認し、旧形式または選択プロファイルを解析して検証成功時だけ反映します。
 * @param[in] _filePath 入力パスです。
 * @param[out] _settings 成功時のみ置き換える設定です。
 * @return 成功時trueです。
 */
bool ClientSettingsSerializer::Load(
    const std::string& _filePath,
    ClientSettings& _settings)
{
    ClientConnectionProfiles profiles;
    if (!LoadProfiles(_filePath, profiles))
    {
        return false;
    }
    const ClientConnectionProfile* selected = profiles.Find(profiles.m_selectedProfile);
    if (selected == nullptr || !selected->m_isConfigured)
    {
        return false;
    }
    _settings = selected->m_settings;
    return true;
}

bool ClientSettingsSerializer::LoadProfiles(
    const std::string& _filePath,
    ClientConnectionProfiles& _profiles)
{
    std::ifstream input(DataPathResolver::Resolve(_filePath));
    if (!input)
    {
        return false;
    }

    // 設定ファイルの識別子と版を確認し、別形式のデータを接続先として解釈しないようにします。
    std::string signature;
    std::uint32_t version = 0;
    input >> signature >> version;
    if (signature != "HKCLIENT_SETTINGS"
        || (version != SETTINGS_VERSION && version != PROFILE_SETTINGS_VERSION))
    {
        return false;
    }

    // 旧版の4番号は従来どおり読みます。新版の3番号と取り違えて接続先を変えないためです。
    std::uint32_t maximumProfile = 4;
    if (version == PROFILE_SETTINGS_VERSION)
    {
        maximumProfile = 3;
    }

    ClientSettings restoredSettings;
    restoredSettings.m_serverPort = 0;
    // 旧版の4件も保持し、番号の読み替えでアドレスを取り違えないようにします。
    std::array<ClientSettings, 4> profiles;
    for (auto& profile : profiles)
    {
        // 未登録の接続先を既定のlocalhostへフォールバックさせません。
        profile.m_serverAddress.clear();
        profile.m_serverPort = 0;
    }
    std::array<bool, 4> registered{};
    std::uint32_t selectedProfile = 0;
    std::uint32_t currentProfile = 0;
    bool hasProfiles = false;
    bool hasLegacyFields = false;
    std::string key;
    while (input >> key)
    {
        // 選択番号・開始・終了を管理し、プロファイルの入れ子や同じ番号の再登録を拒否します。
        if (key == "select_profile")
        {
            if (currentProfile != 0 || selectedProfile != 0)
            {
                return false;
            }
            if (!ReadNumber(input, maximumProfile, selectedProfile))
            {
                return false;
            }
            continue;
        }
        if (key == "profile")
        {
            std::uint32_t id = 0;
            if (currentProfile != 0)
            {
                return false;
            }
            if (!ReadNumber(input, maximumProfile, id))
            {
                return false;
            }
            if (registered[id - 1])
            {
                return false;
            }
            registered[id - 1] = true;
            currentProfile = id;
            hasProfiles = true;
            continue;
        }
        if (key == "end_profile")
        {
            if (currentProfile == 0)
            {
                return false;
            }
            currentProfile = 0;
            continue;
        }

        // プロファイル内なら該当番号へ、外なら旧形式の単一設定へ読み取った項目を格納します。
        ClientSettings* targetSettings = &restoredSettings;
        if (currentProfile != 0)
        {
            targetSettings = &profiles[currentProfile - 1];
        }
        ClientSettings& target = *targetSettings;
        if (key == "lobby_url")
        {
            input >> std::quoted(target.m_lobbyUrl);
        }
        else if (key == "server_address")
        {
            input >> std::quoted(target.m_serverAddress);
        }
        else if (key == "server_ipv6_address")
        {
            input >> std::quoted(target.m_serverIpv6Address);
        }
        else if (key == "server_ipv4_address")
        {
            input >> std::quoted(target.m_serverIpv4Address);
        }
        else if (key == "server_port")
        {
            std::uint32_t serverPort = 0;
            if (!ReadNumber(input, (std::numeric_limits<std::uint16_t>::max)(), serverPort))
            {
                return false;
            }
            target.m_serverPort = static_cast<std::uint16_t>(serverPort);
        }
        else
        {
            input.ignore((std::numeric_limits<std::streamsize>::max)(), '\n');
            continue;
        }

        if (currentProfile == 0)
        {
            hasLegacyFields = true;
        }
        if (!input)
        {
            return false;
        }
    }

    if (input.bad() || currentProfile != 0)
    {
        return false;
    }
    // 新版は接続種別の選択を必須にし、欠落時に単一設定へ読み替えません。
    if (version == PROFILE_SETTINGS_VERSION && !hasProfiles)
    {
        return false;
    }
    if (hasProfiles || selectedProfile != 0)
    {
        // 旧形式との混在、未登録番号、閉じ忘れは曖昧な接続先を作るため拒否します。
        if (hasLegacyFields || selectedProfile == 0 || !registered[selectedProfile - 1])
        {
            return false;
        }
        restoredSettings = profiles[selectedProfile - 1];
    }

    if (!IsValidSettings(restoredSettings))
    {
        return false;
    }

    // ファイルの版ごとに、画面で使う3種類へ対応させます。
    ClientConnectionProfiles restoredProfiles;
    if (version == PROFILE_SETTINGS_VERSION)
    {
        for (ClientConnectionProfile& profile : restoredProfiles.m_entries)
        {
            const std::size_t index = static_cast<std::size_t>(profile.m_id) - 1;
            if (registered[index])
            {
                SetProfile(restoredProfiles, profile.m_id, profiles[index]);
            }
        }
        restoredProfiles.m_selectedProfile = static_cast<ClientConnectionProfileId>(selectedProfile);
    }
    else if (hasProfiles)
    {
        // 旧1は同一PC、旧2はLANです。新しい表示番号をそのまま旧ファイルへ当てはめません。
        if (registered[0])
        {
            SetProfile(restoredProfiles, ClientConnectionProfileId::SamePc, profiles[0]);
        }
        if (registered[1])
        {
            SetProfile(restoredProfiles, ClientConnectionProfileId::Lan, profiles[1]);
        }

        // 旧3/4の自動合流は別ポートや別サーバーを混ぜる恐れがあります。
        // 選択中の旧3/4を優先し、元ファイルの両方の値はそのまま残します。
        std::size_t serverIndex = 2;
        if (selectedProfile == 4
            || (selectedProfile != 3 && (!registered[2] || !IsValidSettings(profiles[2]))))
        {
            serverIndex = 3;
        }
        if (registered[serverIndex])
        {
            SetProfile(restoredProfiles, ClientConnectionProfileId::Server, profiles[serverIndex]);
        }
        if (selectedProfile == 1)
        {
            restoredProfiles.m_selectedProfile = ClientConnectionProfileId::SamePc;
        }
        else if (selectedProfile == 2)
        {
            restoredProfiles.m_selectedProfile = ClientConnectionProfileId::Lan;
        }
        else
        {
            restoredProfiles.m_selectedProfile = ClientConnectionProfileId::Server;
        }
    }
    else
    {
        // 単一設定も上書きせずに使います。LANのアドレスは推測で作りません。
        ClientSettings samePc;
        samePc.m_serverAddress = "localhost";
        samePc.m_serverIpv6Address = "::1";
        samePc.m_serverIpv4Address = "127.0.0.1";
        samePc.m_serverPort = restoredSettings.m_serverPort;
        SetProfile(restoredProfiles, ClientConnectionProfileId::SamePc, samePc);
        if (IsSamePcSettings(restoredSettings))
        {
            SetProfile(restoredProfiles, ClientConnectionProfileId::SamePc, restoredSettings);
            restoredProfiles.m_selectedProfile = ClientConnectionProfileId::SamePc;
        }
        else
        {
            SetProfile(restoredProfiles, ClientConnectionProfileId::Server, restoredSettings);
            restoredProfiles.m_selectedProfile = ClientConnectionProfileId::Server;
        }
    }

    // 読み込み失敗時は元の一覧を変えず、完全な結果だけを呼び出し元へ渡します。
    _profiles = std::move(restoredProfiles);
    return true;
}

bool ClientSettingsSerializer::LoadConnectionChoice(ClientConnectionProfileId& _profileId)
{
    std::ifstream input(DataPathResolver::Resolve(CONNECTION_CHOICE_PATH));
    std::string signature;
    std::uint32_t version = 0;
    std::string key;
    std::uint32_t profile = 0;
    if (!(input >> signature >> version >> key)
        || signature != "HKCLIENT_CONNECTION_SELECTION" || version != 1 || key != "profile"
        || !ReadNumber(input, 3, profile))
    {
        return false;
    }
    input >> std::ws;
    if (!input.eof() || input.bad())
    {
        return false;
    }
    _profileId = static_cast<ClientConnectionProfileId>(profile);
    return true;
}

bool ClientSettingsSerializer::SaveConnectionChoice(ClientConnectionProfileId _profileId)
{
    const auto profile = static_cast<std::uint32_t>(_profileId);
    if (profile < 1 || profile > 3)
    {
        return false;
    }
    const std::string contents = "HKCLIENT_CONNECTION_SELECTION 1\nprofile "
        + std::to_string(profile) + "\n";
    return JsonStoreSupport::WriteAtomically(
        DataPathResolver::Resolve(CONNECTION_CHOICE_PATH), contents);
}

/**
 * @brief クライアント接続設定を保存します。
 * @details 接続先とポートを検証し、保存先ディレクトリを作ってIPv6・IPv4候補を含む単一設定を書き込みます。
 * @param[in] _filePath 保存先です。
 * @param[in] _settings 保存する設定です。
 * @return 成功時trueです。
 */
bool ClientSettingsSerializer::Save(
    const std::string& _filePath,
    const ClientSettings& _settings)
{
    if (!IsValidSettings(_settings))
    {
        return false;
    }

    // 保存先の親フォルダーを用意し、作成できない場合はファイルを開く前に終了します。
    const std::filesystem::path outputPath = DataPathResolver::Resolve(_filePath);
    if (outputPath.has_parent_path())
    {
        std::error_code errorCode;
        std::filesystem::create_directories(outputPath.parent_path(), errorCode);
        if (errorCode)
        {
            return false;
        }
    }

    std::ofstream output(outputPath, std::ios::trunc);
    if (!output)
    {
        return false;
    }

    // 保存時は単一接続先の形式を使い、IPv6・IPv4候補と共通ポートを記録します。
    output << "HKCLIENT_SETTINGS " << SETTINGS_VERSION << '\n'
        << "lobby_url " << std::quoted(_settings.m_lobbyUrl) << '\n'
        << "server_address " << std::quoted(_settings.m_serverAddress) << '\n'
        << "server_ipv6_address " << std::quoted(_settings.m_serverIpv6Address) << '\n'
        << "server_ipv4_address " << std::quoted(_settings.m_serverIpv4Address) << '\n'
        << "server_port " << _settings.m_serverPort << '\n';

    return output.good();
}


