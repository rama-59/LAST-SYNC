#include "MatchRejoinStore.h"
#include "02-Debug/Logger.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/JsonStoreSupport.h"
#include "12-Network/UserName.h"
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <dpapi.h>
#pragma comment(lib, "Crypt32.lib")

namespace
{
    // 最長のBRと入場待ちを含めた保存上限。実際の再入場可否はGoBattleが決めます。
    constexpr std::int64_t TICKET_LIFETIME_SECONDS = 15 * 60;

    /** @brief 保存期限の比較用に現在のUnix秒を取得します。 */
    std::int64_t NowSeconds()
    {
        using namespace std::chrono;
        return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    }

    /** @brief 長さを含むバイト列をWindowsの暗号化APIに渡します。 */
    DATA_BLOB AsBlob(std::string& _bytes)
    {
        return { static_cast<DWORD>(_bytes.size()), reinterpret_cast<BYTE*>(_bytes.data()) };
    }
}

// ゲストでは呼び出さず、元のWindowsユーザー・プロフィール・接続先でだけ復号します。
void MatchRejoinStore::Configure(const UserId& _owner, const std::string& _lobbyUrl, const std::string& _lanHost)
{
    *this = {};
    if (!UserIdUtility::IsValid(_owner)) return;
    const auto owner = UserIdUtility::ToString(_owner);
    m_path = DataPathResolver::Resolve("Data/Settings/Profiles") / (owner + ".hkrejoin");
    m_context = "HKREJOIN1\n" + owner + "\n" + _lobbyUrl + "\n" + _lanHost;
    std::ifstream input(m_path, std::ios::binary | std::ios::ate);
    const std::streamoff size = input.tellg();
    if (size <= 0 || size > 16384) return;
    std::string encrypted(static_cast<std::size_t>(size), '\0');
    if (!input.seekg(0).read(encrypted.data(), size)) return;
    input.close();

    auto bytes = AsBlob(encrypted);
    auto context = AsBlob(m_context);
    DATA_BLOB plain{};
    if (!CryptUnprotectData(&bytes, nullptr, &context, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) return;
    std::istringstream fields(std::string(reinterpret_cast<char*>(plain.pbData), plain.cbData));
    LocalFree(plain.pbData);

    std::string name, assignment;
    std::uint64_t fingerprint = 0;
    if (!(fields >> m_expiresAt >> m_clientId >> m_streamId >> fingerprint >> std::quoted(name)) ||
        !std::getline(fields >> std::ws, assignment) || !CanRejoin() || !fingerprint ||
        !UserNamePolicy::ValidateRequestedName(name) || !LobbyClient::ParseState(assignment, m_assignment) ||
        m_assignment.phase != LobbyClient::Phase::Playing)
    {
        Forget();
        return;
    }
    m_assignment.playerName = std::move(name);
    m_assignment.mapFingerprint = fingerprint;
}

// 新規接続で確定した情報から復帰用の最小限の割り当てを作り、暗号文だけを置換保存します。
bool MatchRejoinStore::Remember(const LobbyClient::State& _assignment, ClientId _clientId,
                                const std::string& _name, std::uint64_t _mapFingerprint, std::uint64_t _streamId)
{
    if (m_path.empty()) return false;
    m_clientId = _clientId;
    m_streamId = _streamId;
    m_expiresAt = NowSeconds() + TICKET_LIFETIME_SECONDS;
    m_assignment = {};
    m_assignment.phase = LobbyClient::Phase::Playing;
    m_assignment.host = _assignment.host;
    m_assignment.port = _assignment.port;
    m_assignment.matchId = _assignment.matchId;
    m_assignment.joinIdentity = _assignment.joinIdentity;
    m_assignment.mapFingerprint = _mapFingerprint;
    m_assignment.playerName = _name;

    auto token = UserIdUtility::ToString(m_assignment.joinIdentity);
    std::erase(token, '-');
    std::ostringstream fields;
    fields << m_expiresAt << ' ' << m_clientId << ' ' << m_streamId << ' ' << _mapFingerprint << ' ' << std::quoted(_name)
           << " playing " << m_assignment.host << ' ' << m_assignment.port << ' ' << token << ' ' << m_assignment.matchId;
    auto serialized = fields.str();
    auto bytes = AsBlob(serialized);
    auto context = AsBlob(m_context);
    DATA_BLOB encrypted{};
    if (!CryptProtectData(&bytes, nullptr, &context, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &encrypted)) return false;
    const std::string contents(reinterpret_cast<char*>(encrypted.pbData), encrypted.cbData);
    LocalFree(encrypted.pbData);
    return JsonStoreSupport::WriteAtomically(m_path, contents);
}

// 破棄後は同じ試合への復帰ボタンを表示しません。
void MatchRejoinStore::Forget()
{
    m_assignment = {};
    m_clientId = INVALID_CLIENT_ID;
    m_streamId = 0;
    m_expiresAt = 0;
    if (m_path.empty()) return;
    std::error_code error;
    std::filesystem::remove(m_path, error);
    if (error) Logger::Warning("[MatchRejoin] Could not remove saved ticket.");
}

// 期限切れや未構成のプロフィールからの接続を防ぎます。
bool MatchRejoinStore::CanRejoin() const
{
    return IsValidClientId(m_clientId) && m_streamId != 0 && m_expiresAt > NowSeconds();
}
