#include "ReplayHistory.h"
#include "ReplayTransfer.h"
#include "08-Platform/DataPathResolver.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

namespace
{
    constexpr std::size_t MAX_ENTRIES = 1000;
    constexpr std::uintmax_t MAX_HISTORY_BYTES = 1024 * 1024;

    /** @brief 戦闘参加券から閲覧専用資格を導出します。 @param[in] admission 戦闘参加券です。 @return 復帰に利用できない閲覧資格です。 */
    UserId DeriveViewIdentity(const UserId& admission)
    {
        if (!UserIdUtility::IsValid(admission))
        {
            return {};
        }
        auto token = UserIdUtility::ToString(admission);
        std::erase(token, '-');
        const auto digest = MapDownloadCache::Hash("HKReplayView1:" + token);
        const auto text = digest.substr(0, 8) + "-" + digest.substr(8, 4) + "-" + digest.substr(12, 4) +
            "-" + digest.substr(16, 4) + "-" + digest.substr(20, 12);
        UserId result;
        UserIdUtility::Parse(text, result);
        return result;
    }

    /** @brief 履歴の接続先と資格の形式を検証します。 @param[in] entry 検証する履歴です。 @return 正常ならtrueです。 */
    bool IsValidEntry(const ReplayHistory::Entry& entry)
    {
        ReplayTransfer transfer;
        return entry.clientId != 0 && entry.unixSeconds != 0 &&
            (entry.lobbyUrl.starts_with("tcp://") || entry.lobbyUrl.starts_with("tls://")) &&
            LobbyClient::IsAllowedUrl(entry.lobbyUrl) && UserIdUtility::IsValid(entry.viewIdentity) &&
            entry.mapName.size() <= 96 && entry.mapName.find_first_of("\r\n") == std::string::npos &&
            transfer.Begin(entry.RequestPayload());
    }
}

// 試合IDと小文字16進の閲覧専用資格を、ワーカーへ渡す内部形式に変換します。
std::string ReplayHistory::Entry::RequestPayload() const
{
    auto token = UserIdUtility::ToString(viewIdentity);
    std::erase(token, '-');
    return matchId + " " + token;
}

// プロフィール別の保存先を決め、全行の検証完了後にだけ履歴を公開します。
bool ReplayHistory::Configure(const UserId& userId, bool isPersistent, const std::filesystem::path& directory)
{
    m_entries.clear();
    m_path.clear();
    m_error.clear();
    m_isConfigured = false;
    if (!isPersistent)
    {
        m_isConfigured = true;
        return true;
    }
    if (!UserIdUtility::IsValid(userId))
    {
        m_error = "Replay history requires a valid profile.";
        return false;
    }
    const auto parent = directory.empty() ? DataPathResolver::Resolve("Data/Settings/ReplayHistory") : directory;
    m_path = parent /
        (UserIdUtility::ToString(userId) + ".hkhistory");
    std::error_code error;
    if (!std::filesystem::exists(m_path, error) && !error)
    {
        m_isConfigured = true;
        return true;
    }
    const auto size = std::filesystem::file_size(m_path, error);
    if (error || size > MAX_HISTORY_BYTES)
    {
        m_error = "Could not read replay history.";
        return false;
    }
    std::ifstream input(m_path, std::ios::binary);
    std::string signature;
    std::getline(input, signature);
    if (signature != "HKREPLAYHISTORY 1" && signature != "HKREPLAYHISTORY 2" && signature != "HKREPLAYHISTORY 3")
    {
        m_error = "Unsupported replay history format.";
        return false;
    }
    std::vector<Entry> entries;
    std::string line;
    while (std::getline(input, line))
    {
        Entry entry;
        std::string token, extra;
        std::istringstream parser(line);
        if (!(parser >> entry.unixSeconds >> entry.clientId >> std::quoted(entry.lobbyUrl) >>
            std::quoted(entry.matchId) >> std::quoted(token)) ||
            (signature != "HKREPLAYHISTORY 1" && !(parser >> std::quoted(entry.mapName))) || (parser >> extra) ||
            !UserIdUtility::Parse(token, entry.viewIdentity) || entries.size() >= MAX_ENTRIES)
        {
            m_error = "Replay history contains invalid data.";
            return false;
        }
        if (signature != "HKREPLAYHISTORY 3")
        {
            entry.viewIdentity = DeriveViewIdentity(entry.viewIdentity);
        }
        if (!IsValidEntry(entry))
        {
            m_error = "Replay history contains invalid data.";
            return false;
        }
        entries.push_back(std::move(entry));
    }
    if (input.bad())
    {
        m_error = "Could not read replay history.";
        return false;
    }
    m_entries = std::move(entries);
    m_isConfigured = true;
    // 旧開発版の参加券をディスクに残さないよう、検証済みの全履歴を閲覧専用形式へ更新します。
    input.close();
    return signature == "HKREPLAYHISTORY 3" || Save();
}

// 成功した戦闘参加だけを追加し、再接続では同じ試合の履歴を更新します。
bool ReplayHistory::Remember(const std::string& lobbyUrl, const LobbyClient::State& assignment, std::uint32_t clientId,
    const std::string& mapName)
{
    if (!m_isConfigured)
    {
        return false;
    }
    Entry entry;
    entry.lobbyUrl = lobbyUrl;
    entry.matchId = assignment.matchId;
    if (mapName.size() <= 96 && mapName.find_first_of("\r\n") == std::string::npos) entry.mapName = mapName;
    entry.viewIdentity = DeriveViewIdentity(assignment.joinIdentity);
    entry.clientId = clientId;
    entry.unixSeconds = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    if (!IsValidEntry(entry))
    {
        m_error = "Could not save replay credentials.";
        return false;
    }
    const auto existing = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& previous)
    {
        return previous.lobbyUrl == lobbyUrl && previous.matchId == entry.matchId;
    });
    if (existing != m_entries.end())
    {
        entry.unixSeconds = existing->unixSeconds;
        m_entries.erase(existing);
    }
    m_entries.insert(m_entries.begin(), std::move(entry));
    if (m_entries.size() > MAX_ENTRIES)
    {
        m_entries.resize(MAX_ENTRIES);
    }
    return Save();
}

// プロフィール所有者が、一時ファイル経由で完全な履歴へ置き換えます。
bool ReplayHistory::Save()
{
    m_error.clear();
    if (m_path.empty())
    {
        return true;
    }
    std::error_code error;
    std::filesystem::create_directories(m_path.parent_path(), error);
    if (error)
    {
        m_error = "Could not create replay history directory.";
        return false;
    }
    const auto identity = UserIdUtility::Create();
    if (!UserIdUtility::IsValid(identity))
    {
        m_error = "Could not create replay history temporary file.";
        return false;
    }
    const std::filesystem::path temporary = m_path.native() + L"." +
        std::filesystem::path(UserIdUtility::ToString(identity)).native() + L".tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output << "HKREPLAYHISTORY 3\n";
    for (const auto& entry : m_entries)
    {
        output << entry.unixSeconds << ' ' << entry.clientId << ' ' << std::quoted(entry.lobbyUrl) << ' ' <<
            std::quoted(entry.matchId) << ' ' << std::quoted(UserIdUtility::ToString(entry.viewIdentity)) << ' '
            << std::quoted(entry.mapName) << '\n';
    }
    output.close();
    if (!output || !MoveFileExW(temporary.c_str(), m_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        std::filesystem::remove(temporary, error);
        m_error = "Could not save replay history.";
        return false;
    }
    return true;
}
