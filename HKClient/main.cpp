#include <memory>
#include <exception>
#include <string>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <stdexcept>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "12-Network/LossyTransport.h"
#include "12-Network/Reliable/ReliableTransport.h"
#include "12-Network/UDPTransport/UdpTransport.h"

#include "02-Debug/CrashHandler.h"
#include "02-Debug/Logger.h"
#include "08-Platform/WindowGridLayout.h"
#include "HKGameShared/Settings/PlayerBodySettingsSerializer.h"
#include "HKGameShared/World/Map/MapData.h"
#include "HKGameShared/World/Map/MapDataSerializer.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKClientRuntime/Network/Lobby/LobbyProtocol.h"
#include "HKClientRuntime/Application/Settings/ClientSettings.h"
#include "HKClientRuntime/Application/Settings/ClientSettingsSerializer.h"
#include "HKClientRuntime/Application/Profile/ClientProfileStore.h"
#include "12-Network/NetworkProtocol.h"

/**
 * @brief UDPクライアントを起動してClientRuntimeを実行します。
 * @details 設定と起動引数から通信先を選び、通信層と利用者プロファイルを用意してClientRuntimeの実行へ渡します。
 * @param _instance [In] 現在のアプリケーションインスタンスです。
 * @param _previousInstance [In] 常にnullptrとなる旧インスタンスです。
 * @param _commandLine [In] 実行ファイル名を除いたコマンドライン引数です。
 * @param _showCommand [In] ウィンドウの初期表示状態です。
 * @return 正常終了時は0、初期化失敗時は1を返します。
 */
int WINAPI WinMain(
    [[maybe_unused]] HINSTANCE _instance,
    [[maybe_unused]] HINSTANCE _previousInstance,
    [[maybe_unused]] LPSTR _commandLine,
    [[maybe_unused]] int _showCommand)
{
    CrashHandler::Install();
    try
    {
    constexpr float LOSSY_SCENARIO_DROP_RATE = 0.1f;
    constexpr std::chrono::milliseconds LOSSY_SCENARIO_ROUND_TRIP_DELAY{ 250 };
    constexpr std::string_view CLIENT_SETTINGS_PATH = "Data/Settings/ClientSettings.hksettings";
    constexpr std::string_view CLIENT_PROFILE_PATH = "Data/Settings/ClientProfile.hkprofile";

    const std::unordered_map<std::string, std::string> scenarios{
        { "connect-rtt", "RTT updates about once per second" },
        { "client-graceful", "Server removes the client object immediately" },
        { "client-kill", "Terminate this process externally; server removes the object after about five seconds" },
        { "server-graceful", "Last reason becomes ServerShutdown" },
        { "server-kill", "Terminate the server externally; last reason becomes Timeout after about five seconds" },
        { "reconnect", "Restart this client; a new ClientId is assigned from the same local port" },
        { "lossy", "Adds 10 percent packet loss and 250ms one-way send delay" },
    };
    // 当たり判定のCapsule寸法はサーバーとクライアントで一致させる必要があります。
    (void)PlayerBodySettingsSerializer::LoadAndApply();

    std::string mapPath = "Data/Maps/Default.hkmap";
    std::string scenarioName;
    std::string profileSlot;
    bool isReviewSession = false;
    bool isDevLobby = false;
    bool isGuest = false;
    // 保存済みの通信設定を起点にし、この後の起動引数で接続先やポートを上書きします。
    ClientConnectionProfiles connectionProfiles;
    if (!ClientSettingsSerializer::LoadProfiles(std::string(CLIENT_SETTINGS_PATH), connectionProfiles))
    {
        Logger::Error("[HKClient] Failed to load client settings.");
        return 1;
    }

    // 選択だけを復元します。アドレスの一覧や利用者プロフィールは書き換えません。
    ClientConnectionProfileId savedChoice;
    if (ClientSettingsSerializer::LoadConnectionChoice(savedChoice))
    {
        const ClientConnectionProfile* savedProfile = connectionProfiles.Find(savedChoice);
        if (savedProfile != nullptr)
        {
            if (savedProfile->m_isConfigured)
            {
                connectionProfiles.m_selectedProfile = savedChoice;
            }
        }
    }
    ClientConnectionProfile* selectedProfile = connectionProfiles.Find(connectionProfiles.m_selectedProfile);
    if (selectedProfile == nullptr)
    {
        Logger::Error("[HKClient] Invalid connection profile.");
        return 1;
    }
    ClientSettings clientSettings = selectedProfile->m_settings;

    bool hasSingleServerOverride = false;
    bool hasAddressPairOverride = false;
    std::string lanHost;
    WindowCreateDesc windowDesc;
    windowDesc.m_title = L"LAST SYNC";
    std::uint16_t serverPort = clientSettings.m_serverPort;
    if (__argc > 1)
    {
        // Windows CRTが引用符を解釈した引数を使い、空白を含むパスも一つの値として読みます。
        for (int argumentIndex = 1; argumentIndex < __argc; ++argumentIndex)
        {
            const std::string argument = __argv[argumentIndex];

            constexpr std::string_view scenarioPrefix = "--scenario=";
            constexpr std::string_view serverPrefix = "--server=";
            constexpr std::string_view ipv6Prefix = "--server-ipv6=";
            constexpr std::string_view ipv4Prefix = "--server-ipv4=";
            constexpr std::string_view portPrefix = "--port=";
            constexpr std::string_view LOBBY_URL_PREFIX = "--lobby-url=";
            constexpr std::string_view LAN_HOST_PREFIX = "--lan-host=";
            constexpr std::string_view WINDOW_TILE_PREFIX = "--window-tile=";
            // 通信確認用シナリオは既知の名前だけを受け付け、用途不明の指定は起動エラーにします。
            if (argument == "--go-battle")
            {
                // 既存ランチャーの引数を受け付ける。射線表示は常にGoBattle方式です。
                continue;
            }
            else if (argument.starts_with(scenarioPrefix))
            {
                scenarioName = argument.substr(scenarioPrefix.size());
                if (!scenarios.contains(scenarioName))
                {
                    Logger::Error("[HKClient] Unknown scenario.");
                    return 1;
                }
            }
            else if (argument.starts_with("--map="))
            {
                mapPath = argument.substr(6);
            }
            else if (argument.starts_with("--profile-slot="))
            {
                profileSlot = argument.substr(15);
                if (profileSlot.empty() || profileSlot.size() > 24 ||
                    profileSlot.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos)
                {
                    Logger::Error("[HKClient] Invalid --profile-slot (use 1-24 lowercase letters, digits or hyphens).");
                    return 1;
                }
            }
            else if (argument == "--guest")
            {
                isGuest = true;
            }
            else if (argument == "--review-session")
            {
                isReviewSession = true;
            }
            else if (argument == "--dev-lobby")
            {
                isDevLobby = true;
            }
            else if (argument.starts_with(LOBBY_URL_PREFIX))
            {
                const std::string lobbyUrl = argument.substr(LOBBY_URL_PREFIX.size());
                if (!LobbyClient::IsAllowedUrl(lobbyUrl))
                {
                    Logger::Error("[HKClient] --lobby-url requires tls://host:port, tcp://host:port, or a supported legacy HTTPS URL.");
                    return 1;
                }
                clientSettings.m_lobbyUrl = lobbyUrl;
            }
            else if (argument.starts_with(LAN_HOST_PREFIX) || argument.starts_with("--lobby-route-host="))
            {
                lanHost = argument.substr(argument.find('=') + 1);
                if (!LobbyClient::IsAllowedLanHost(lanHost))
                {
                    Logger::Error("[HKClient] --lan-host requires a private IPv4 address.");
                    return 1;
                }
            }
            else if (argument.starts_with(WINDOW_TILE_PREFIX))
            {
                if (!WindowGridLayout::TryParse(std::string_view(argument).substr(WINDOW_TILE_PREFIX.size()),
                    windowDesc.m_gridIndex, windowDesc.m_gridCount))
                {
                    Logger::Error("[HKClient] --window-tile requires slot/count with 1 <= slot <= count <= 20.");
                    return 1;
                }
            }
            else if (argument.starts_with(serverPrefix))
            {
                clientSettings.m_serverAddress = argument.substr(serverPrefix.size());
                if (clientSettings.m_serverAddress.empty() || hasAddressPairOverride)
                {
                    Logger::Error("[HKClient] --server requires an address and cannot be mixed with --server-ipv6/--server-ipv4.");
                    return 1;
                }
                // 単独指定では保存済みの別サーバー候補へ接続しないようにします。
                hasSingleServerOverride = true;
                clientSettings.m_serverIpv6Address.clear();
                clientSettings.m_serverIpv4Address.clear();
            }
            else if (argument.starts_with(ipv6Prefix) || argument.starts_with(ipv4Prefix))
            {
                const bool isIpv6 = argument.starts_with(ipv6Prefix);
                std::size_t prefixLength = ipv4Prefix.size();
                if (isIpv6)
                {
                    prefixLength = ipv6Prefix.size();
                }
                const std::string address = argument.substr(prefixLength);
                if (address.empty() || hasSingleServerOverride)
                {
                    Logger::Error("[HKClient] Address pair options require an address and cannot be mixed with --server.");
                    return 1;
                }
                // 最初の候補指定でファイルの候補を両方消し、CLIで指定したサーバーだけを使います。
                if (!hasAddressPairOverride)
                {
                    clientSettings.m_serverIpv6Address.clear();
                    clientSettings.m_serverIpv4Address.clear();
                    hasAddressPairOverride = true;
                }
                if (isIpv6)
                {
                    clientSettings.m_serverIpv6Address = address;
                }
                else
                {
                    clientSettings.m_serverIpv4Address = address;
                }
            }
            else if (argument.starts_with(portPrefix))
            {
                try
                {
                    // ポートを整数へ変換し、0または16ビット範囲外の指定はエラーにします。
                    const unsigned long parsedPort = std::stoul(argument.substr(portPrefix.size()));
                    if (parsedPort == 0 || parsedPort > UINT16_MAX)
                    {
                        throw std::out_of_range("port");
                    }
                    serverPort = static_cast<std::uint16_t>(parsedPort);
                }
                catch (const std::exception&)
                {
                    Logger::Error("[HKClient] Invalid server port.");
                    return 1;
                }
            }
            else
            {
                Logger::Error("[HKClient] Unknown command-line argument.");
                return 1;
            }

        }
    }

    // 開発用の直通起動は専用のSSH転送先とテスト用の席だけに限定します。
    if (isDevLobby && (isReviewSession || !scenarioName.empty() || !lanHost.empty()
        || clientSettings.m_lobbyUrl != "tcp://127.0.0.1:28082" || (!isGuest && profileSlot != "dev-vm")))
    {
        Logger::Error("[HKClient] --dev-lobby requires the development tunnel and a dev-vm or guest seat.");
        return 1;
    }
    if (isReviewSession)
    {
        if (windowDesc.m_gridCount == 0 || !profileSlot.empty() || !scenarioName.empty() || isGuest)
        {
            Logger::Error("[HKClient] --review-session requires --window-tile=N/count and a normal lobby launch.");
            return 1;
        }
        isGuest = windowDesc.m_gridIndex > 0;
    }
    if (isGuest && !profileSlot.empty())
    {
        Logger::Error("[HKClient] --guest cannot use a saved --profile-slot.");
        return 1;
    }
    if (!lanHost.empty() && (!clientSettings.m_lobbyUrl.starts_with("tls://") || !scenarioName.empty()))
    {
        Logger::Error("[HKClient] --lan-host requires normal startup with a TLS lobby URL.");
        return 1;
    }

    // 全保存スロット・インストール先で共通。最後のハンドルは異常終了時にもOSが閉じます。
    std::unique_ptr<void, decltype(&CloseHandle)> mainInstance(nullptr, &CloseHandle);
    if (!isGuest)
    {
        HANDLE handle = CreateMutexW(nullptr, FALSE, L"Global\\HKFrameWorkV2.HKClient.Main");
        const DWORD status = GetLastError();
        mainInstance.reset(handle);
        if (!mainInstance)
        {
            Logger::Error("[HKClient] Could not open main instance mutex: " + std::to_string(status));
            return 1;
        }
        if (status == ERROR_ALREADY_EXISTS)
        {
            Logger::Info("[HKClient] Main client already running.");
            return 0;
        }
    }

    // 分割起動は主画面の物理座標で揃えます。ウィンドウ生成前にsystem DPI-awareへ切り替えます。
    if (windowDesc.m_gridCount != 0 && !IsProcessDPIAware() && !SetProcessDPIAware())
    {
        Logger::Error("[HKClient] Failed to enable DPI awareness for tiled windows.");
        return 1;
    }

    MapData selectedMap;
    bool isMapLoaded = false;
    if (!mapPath.empty())
    {
        isMapLoaded = MapDataSerializer::Load(mapPath, selectedMap);
    }
    if (!isMapLoaded)
    {
        Logger::Error("[HKClient] Invalid --map: " + mapPath);
        return 1;
    }
    Logger::Info("[HKClient] Selected map: " + selectedMap.m_name);

    // 最終的に使う候補をIPv6の角括弧付き表記で整形し、ログと接続画面の表示へ渡します。
    clientSettings.m_serverPort = serverPort;
    selectedProfile->m_settings = clientSettings;
    selectedProfile->m_isConfigured = !clientSettings.GetServerHosts().empty() && serverPort != 0;
    const std::string endpointLabel = clientSettings.GetEndpointLabel();
    Logger::Info("[HKClient] Connection candidates (IPv6 preferred): " + endpointLabel);

    // 参加のたびにUDPとReliable/Lossyの送信待ち行列を作り直します。
    // UDPをbindしてサーバー候補を登録し、必要な障害設定を加えてReliable層で包みます。
    const auto createTransport = [
        scenarioName,
        LOSSY_SCENARIO_DROP_RATE,
        LOSSY_SCENARIO_ROUND_TRIP_DELAY](const ClientSettings& _settings)
        -> std::unique_ptr<INetworkTransport>
    {
        auto udpTransport = std::make_unique<UdpTransport>(INVALID_CLIENT_ID);
        // 再接続の確認時だけ同じローカルポートを使い、通常時はOSへ空きポートの割り当てを任せます。
        std::uint16_t localPort = 0;
        if (scenarioName == "reconnect")
        {
            localPort = 54001;
        }
        if (!udpTransport->Bind(localPort))
        {
            Logger::Error("[HKClient] Failed to bind UDP port.");
            return nullptr;
        }
        // IPv6/IPv4の個別欄があれば族別に候補を登録し、なければ単一ホストから候補を解決します。
        const bool hasAddressPair = !_settings.m_serverIpv6Address.empty()
            || !_settings.m_serverIpv4Address.empty();
        bool isRegistered = false;
        if (hasAddressPair)
        {
            isRegistered = udpTransport->ConnectAddressPair(NetworkProtocol::SERVER_CLIENT_ID,
                _settings.m_serverIpv6Address, _settings.m_serverIpv4Address, _settings.m_serverPort);
        }
        else
        {
            isRegistered = udpTransport->Connect(NetworkProtocol::SERVER_CLIENT_ID,
                _settings.m_serverAddress, _settings.m_serverPort);
        }
        if (!isRegistered)
        {
            Logger::Error("[HKClient] Failed to register server endpoint.");
            return nullptr;
        }

        // UDPを通信障害の再現層で包み、lossyシナリオの場合だけロスと遅延を有効にします。
        auto lossyTransport = std::make_unique<LossyTransport>(std::move(udpTransport));
        if (scenarioName == "lossy")
        {
            lossyTransport->SetDropRate(LOSSY_SCENARIO_DROP_RATE);
            lossyTransport->SetRoundTripDelay(LOSSY_SCENARIO_ROUND_TRIP_DELAY);
        }
        // 再送とACK管理を外側に置き、通信障害による損失もReliable層から観測できる構成にします。
        return std::make_unique<ReliableTransport>(std::move(lossyTransport));
    };

    std::shared_ptr<ClientProfileStore> profile;
    if (!isGuest)
    {
        profile = std::make_shared<ClientProfileStore>();
        const auto profilePath = profileSlot.empty() ? std::string(CLIENT_PROFILE_PATH)
            : "Data/Settings/Profiles/Seat-" + profileSlot + ".hkprofile";
        if (!profile->Open(profilePath))
        {
            Logger::Error("[HKClient] " + profile->GetError());
            MessageBoxW(nullptr, L"Could not open the main profile. Close any client using it and check the profile directory.",
                L"Main Client", MB_OK | MB_ICONWARNING);
            return 1;
        }
    }
    // ゲストはプロフィールを開かず、既存の一時IDとメモリ内の試合履歴を使います。
    std::wstring reviewTitle;
    if (isDevLobby)
    {
        windowDesc.m_title = isGuest ? L"LAST SYNC - DEV - Guest" : L"LAST SYNC - DEV - Player";
    }
    else if (isReviewSession)
    {
        reviewTitle = isGuest ? L"LAST SYNC - Guest " + std::to_wstring(windowDesc.m_gridIndex)
                              : L"LAST SYNC - Main Client";
        windowDesc.m_title = reviewTitle.c_str();
    }
    else if (isGuest)
    {
        windowDesc.m_title = L"LAST SYNC - Guest";
    }

    std::unique_ptr<INetworkTransport> transport;
    if (!scenarioName.empty())
    {
        transport = createTransport(clientSettings);
        if (!transport)
        {
            return 1;
        }
    }

    std::string scenarioDescription;
    if (!scenarioName.empty())
    {
        scenarioDescription = scenarios.at(scenarioName);
    }
    ClientRuntime runtime(
        std::move(transport),
        false,
        scenarioName,
        scenarioDescription,
        mapPath);
    runtime.ConfigureProfile(profile);
    runtime.ConfigureWindow(windowDesc);
    // 通常起動では参加時にTransportを作り直すフロント画面を使い、シナリオ起動はRuntimeへ直接渡します。
    if (scenarioName.empty())
    {
        runtime.ConfigureFrontend(
            createTransport,
            std::move(connectionProfiles));
        // ロビーから対戦先が割り当てられたときに、専用のUDP Transportを作る処理を登録します。
        runtime.ConfigureLobby(clientSettings.m_lobbyUrl,
            [lanHost, isDevLobby](const std::string& host, std::uint16_t port) -> std::unique_ptr<INetworkTransport>
            {
                // 開発VMには専用の中継ポートしかないため、別の割り当ては接続前に拒否します。
                if (isDevLobby && port != 28016)
                {
                    Logger::Error("[HKClient] Unexpected development battle port.");
                    return nullptr;
                }
                auto udp = std::make_unique<UdpTransport>(INVALID_CLIENT_ID);
                if (!udp->Bind(0))
                {
                    return nullptr;
                }
                // 開発時は自宅LAN内の割当先に直接送らず、このPCのSSH中継にだけ送ります。
                const std::string connectHost = isDevLobby ? "127.0.0.1" : (lanHost.empty() ? host : lanHost);
                if (!udp->Connect(NetworkProtocol::SERVER_CLIENT_ID, connectHost, port))
                {
                    return nullptr;
                }
                auto lossy = std::make_unique<LossyTransport>(std::move(udp));
                return std::make_unique<ReliableTransport>(std::move(lossy));
            }, lanHost);
        if (isDevLobby)
        {
            // 「ロビーへ」と同じ操作を起動時に一度だけ行い、対戦形式の選択はプレイヤーに任せます。
            runtime.OpenLobby();
        }
        if (isReviewSession)
        {
            // 通常画面は単独起動と同じプロフィール名を使い、ゲスト画面だけに連番を付ける。
            if (isGuest)
            {
                runtime.SetUserName("Guest " + std::to_string(windowDesc.m_gridIndex));
            }
        }
    }
    runtime.Run();

        return 0;
    }
    catch (const std::exception& exception)
    {
        Logger::Fatal(std::string("[HKClient] Unhandled std::exception: ") + exception.what());
        return 1;
    }
    catch (...)
    {
        Logger::Fatal("[HKClient] Unhandled non-standard exception.");
        return 1;
    }
}
