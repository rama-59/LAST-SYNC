#include "LobbyClient.h"
#include "LobbyProtocol.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace
{
    // HTTPロビーは短いテキスト応答を定期取得する。要求ごとのWinHTTPハンドルはスコープ終了時に閉じる。
    constexpr std::size_t MaxResponse = 2048;
    struct HandleCloser
    {
        void operator()(void* handle) const
        {
            if (handle)
            {
                WinHttpCloseHandle(handle);
            }
        }
    };
    using Handle = std::unique_ptr<void, HandleCloser>;

    bool Hex(const std::string& text, std::size_t length)
    {
        return text.size() == length && std::all_of(text.begin(), text.end(),
                                                    [](char c)
                                                    {
                                                        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                                                    });
    }

    struct Url
    {
        std::wstring host;
        std::wstring path;
        INTERNET_PORT port = 0;
        bool secure = false;
    };
    // 接続先のURLと要求パスを分ける。認証情報はURLから取らず、平文HTTPはローカル試験用に限る。
    bool ParseUrl(const std::string& text, Url& result)
    {
        if (text.empty())
        {
            return false;
        }

        if (text.size() > 1024)
        {
            return false;
        }

        if (!std::all_of(text.begin(), text.end(),
                         [](unsigned char c)
                         {
                             return c > 32 && c < 127;
                         }))
        {
            return false;
        }
        std::wstring url(text.begin(), text.end());
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = parts.dwUserNameLength =
            parts.dwPasswordLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts))
        {
            return false;
        }

        if (parts.dwUserNameLength)
        {
            return false;
        }

        if (parts.dwPasswordLength)
        {
            return false;
        }

        if (parts.dwExtraInfoLength)
        {
            return false;
        }
        result.host.assign(parts.lpszHostName, parts.dwHostNameLength);
        result.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
        result.port = parts.nPort;
        result.secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
        const bool loopback = result.host == L"127.0.0.1" || result.host == L"[::1]" || result.host == L"::1" ||
                              result.host == L"localhost";
        if (result.host.empty())
        {
            return false;
        }

        if (!result.port)
        {
            return false;
        }

        if (!result.secure)
        {
            if (parts.nScheme != INTERNET_SCHEME_HTTP)
            {
                return false;
            }

            if (!loopback)
            {
                return false;
            }
        }
        while (!result.path.empty() && result.path.back() == L'/')
        {
            result.path.pop_back();
        }
        return true;
    }

    bool Request(const Url& url, const wchar_t* method, const wchar_t* endpoint, const std::string& token,
                 std::string& response, bool& unauthorized, DWORD& error)
    {
        error = 0;
        const auto failed = [&error]()
        {
            error = GetLastError();
            return false;
        };
        unauthorized = false;
        Handle session(
            WinHttpOpen(L"HKLobby/1", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session)
        {
            return failed();
        }
        WinHttpSetTimeouts(session.get(), 2000, 2000, 2000, 2000);
        Handle connection(WinHttpConnect(session.get(), url.host.c_str(), url.port, 0));
        if (!connection)
        {
            return failed();
        }
        const std::wstring path = url.path + endpoint;
        DWORD requestFlags = 0;
        if (url.secure)
        {
            requestFlags = WINHTTP_FLAG_SECURE;
        }
        Handle request(WinHttpOpenRequest(connection.get(), method, path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, requestFlags));
        if (!request)
        {
            return failed();
        }
        // Bearerトークンを元の接続先だけに送り、リダイレクトによる別ホストへの転送や平文への切替を防ぐ。
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)))
        {
            return failed();
        }
        std::wstring headers = L"Accept: text/plain\r\n";
        if (!token.empty())
        {
            headers += L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
        }
        if (!WinHttpSendRequest(request.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        {
            return failed();
        }

        if (!WinHttpReceiveResponse(request.get(), nullptr))
        {
            return failed();
        }
        DWORD status = 0, statusSize = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX))
        {
            return failed();
        }
        unauthorized = status == 401;
        if (status != 200)
        {
            if (status != 201)
            {
                error = status;
                return false;
            }
        }
        // テキスト応答の確保量を制限する。長すぎる応答は解析へ渡さない。
        response.clear();
        char buffer[512];
        DWORD count = 0;
        do
        {
            if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &count))
            {
                return failed();
            }
            if (response.size() + count > MaxResponse)
            {
                return false;
            }
            response.append(buffer, count);
        } while (count);
        if (!response.empty())
        {
            if (response.back() == '\n')
            {
                response.pop_back();
            }
        }
        if (!response.empty())
        {
            if (response.back() == '\r')
            {
                response.pop_back();
            }
        }
        return true;
    }
} // namespace

bool LobbyClient::IsAllowedUrl(const std::string& url)
{
    std::string host;
    std::uint16_t port = 0;

    if (url.starts_with("tcp://"))
    {
        // TCPの接続先はHTTP用URL規則と異なるため、専用のホスト・ポート検証で判定を終える。
        return LobbyProtocol::ParseEndpoint(url, host, port);
    }
    if (url.starts_with("tls://"))
    {
        // TLSでも同じホスト・ポート規則を使う。証明書照合には解析後のホストを渡す。
        return LobbyProtocol::ParseEndpoint(url, host, port);
    }

    Url parsed;
    return ParseUrl(url, parsed);
}

bool LobbyClient::IsTcp() const
{
    if (m_url.starts_with("tls://"))
    {
        return true;
    }
    return m_url.starts_with("tcp://");
}

/** @brief LAN経路のIPv4を検証します。 @param[in] _host 接続先です。 @return プライベートIPv4またはループバックならtrueです。 */
bool LobbyClient::IsAllowedLanHost(const std::string& _host)
{
    std::array<unsigned int, 4> octets{};
    std::size_t offset = 0;
    for (std::size_t index = 0; index < octets.size(); ++index)
    {
        const auto end = _host.find('.', offset);
        const auto length = (end == std::string::npos ? _host.size() : end) - offset;
        if (length == 0 || length > 3 || (length > 1 && _host[offset] == '0'))
        {
            return false;
        }
        const auto* begin = _host.data() + offset;
        const auto parsed = std::from_chars(begin, begin + length, octets[index]);
        if (parsed.ec != std::errc{} || parsed.ptr != begin + length || octets[index] > 255
            || (index < 3) != (end != std::string::npos))
        {
            return false;
        }
        offset += length + 1;
    }
    return octets[0] == 10 || octets[0] == 127
        || (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31)
        || (octets[0] == 192 && octets[1] == 168);
}

std::string LobbyClient::FormatMatchResult(const std::string& detail)
{
    // サーバーが確定した戦績と勝者フラグを表示文へ変換する。得点差から勝者を再計算しない。
    constexpr const char* unavailable = "Match complete. Player results could not be displayed.";
    if (detail.size() > 1024)
    {
        return unavailable;
    }

    if (!std::all_of(detail.begin(), detail.end(),
                     [](unsigned char c)
                     {
                         return c >= 32 && c < 127;
                     }))
    {
        return unavailable;
    }
    std::istringstream input(detail);
    std::string record, result;
    std::vector<std::uint32_t> players;
    while (input >> record)
    {
        std::array<std::uint32_t, 4> fields{};
        std::size_t start = 0;
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            const auto separator = record.find(':', start);
            if ((i < 3) != (separator != std::string::npos))
            {
                return unavailable;
            }
            auto end = separator;
            if (separator == std::string::npos)
            {
                end = record.size();
            }
            const auto parsed = std::from_chars(record.data() + start, record.data() + end, fields[i]);
            if (parsed.ec != std::errc{})
            {
                // 戦績の途中までを表示すると誤解を招くため、変換できないレコードがあれば結果全体を無効にする。
                return unavailable;
            }

            if (parsed.ptr != record.data() + end)
            {
                return unavailable;
            }
            start = end + 1;
        }
        // ID、キル、デス、勝者フラグをサーバーと同じ範囲で扱う。プレイヤーの重複も受け付けない。
        if (fields[0] == 0)
        {
            return unavailable;
        }

        if (fields[1] > 65535)
        {
            return unavailable;
        }

        if (fields[2] > 65535)
        {
            return unavailable;
        }

        if (fields[3] > 1)
        {
            return unavailable;
        }

        if (std::find(players.begin(), players.end(), fields[0]) != players.end())
        {
            return unavailable;
        }
        players.push_back(fields[0]);
        if (!result.empty())
        {
            result += '\n';
        }
        result += "Player " + std::to_string(fields[0]) + ": " + std::to_string(fields[1]);
        if (fields[1] == 1)
        {
            result += " kill / ";
        }
        else
        {
            result += " kills / ";
        }
        result += std::to_string(fields[2]);
        if (fields[2] == 1)
        {
            result += " death";
        }
        else
        {
            result += " deaths";
        }
        if (fields[3] == 1)
        {
            result += " (Winner)";
        }
    }
    if (result.empty())
    {
        return "Match complete. No player results were reported.";
    }
    return result;
}

bool LobbyClient::ParseState(const std::string& text, State& output)
{
    // 状態応答は1行。割り当てや再参加権を途中で公開しないため、解析が終わるまで一時領域に保持する。
    if (text.empty())
    {
        return false;
    }

    if (text.size() > MaxResponse)
    {
        return false;
    }

    if (text.find_first_of("\r\n\0", 0, 3) != std::string::npos)
    {
        return false;
    }
    State state;
    std::istringstream input(text);
    std::string phase;
    input >> phase;
    {
        bool isPlainIdleState = false;
        // 引数のないidleは通常待機。接続情報付きのidleは下の再参加可能な状態として読む。
        if (phase == "idle")
        {
            if (text == "idle")
            {
                isPlainIdleState = true;
            }
        }
        if (isPlainIdleState)
        {
            state.phase = Phase::Idle;
        }
        else if (phase == "queued")
        {
            state.phase = Phase::Queued;
        }
        else if (phase == "preparing")
        {
            state.phase = Phase::Preparing;
        }
        else
        {
            bool isBattleAssignmentState = false;
            // 割り当て済み・対戦中・再参加可能の各状態は、同じ形式で戦闘サーバーの接続情報を持つ。
            if (phase == "assigned")
            {
                isBattleAssignmentState = true;
            }
            else if (phase == "playing")
            {
                isBattleAssignmentState = true;
            }
            else if (phase == "idle")
            {
                isBattleAssignmentState = true;
            }
            if (isBattleAssignmentState)
            {
                if (phase == "assigned")
                {
                    state.phase = Phase::Assigned;
                }
                else if (phase == "playing")
                {
                    state.phase = Phase::Playing;
                }
                else
                {
                    state.phase = Phase::Idle;
                }
                std::string port, token;
                if (!(input >> state.host >> port >> token >> state.matchId))
                {
                    return false;
                }

                if (state.host.size() > 253)
                {
                    return false;
                }

                if (state.matchId.size() > 128)
                {
                    return false;
                }

                if (!Hex(token, 32))
                {
                    return false;
                }
                unsigned int value = 0;
                auto parsed = std::from_chars(port.data(), port.data() + port.size(), value);
                if (parsed.ec != std::errc{})
                {
                    // 応答から有効なUDPポートを得られなければ、戦闘への接続を開始できない。
                    return false;
                }

                if (parsed.ptr != port.data() + port.size())
                {
                    return false;
                }

                if (value == 0)
                {
                    return false;
                }

                if (value > 65535)
                {
                    return false;
                }
                state.port = static_cast<std::uint16_t>(value);
                // HTTP応答の16進文字列を、UDP参加時に送る16バイトの一時IDへ戻す。
                bool any = false;
                for (std::size_t i = 0; i < state.joinIdentity.m_bytes.size(); ++i)
                {
                    const auto digit = [](char c)
                    {
                        if (c <= '9')
                        {
                            return c - '0';
                        }
                        return c - 'a' + 10;
                    };
                    state.joinIdentity.m_bytes[i] =
                        static_cast<std::uint8_t>(digit(token[i * 2]) * 16 + digit(token[i * 2 + 1]));
                    any |= state.joinIdentity.m_bytes[i] != 0;
                }
                if (!any)
                {
                    return false;
                }
            }
            else
            {
                bool isTerminalState = false;
                // 試合結果とサーバー側の失敗は、接続先ではなく表示用の詳細文を受け取る。
                if (phase == "result")
                {
                    isTerminalState = true;
                }
                else if (phase == "failed")
                {
                    isTerminalState = true;
                }
                if (isTerminalState)
                {
                    if (phase == "result")
                    {
                        state.phase = Phase::Result;
                    }
                    else
                    {
                        state.phase = Phase::Failed;
                    }
                    state.remoteFailure = phase == "failed";
                    std::getline(input >> std::ws, state.message);
                    if (state.message.size() > 1024)
                    {
                        return false;
                    }
                    if (!std::all_of(state.message.begin(), state.message.end(),
                                     [](unsigned char c)
                                     {
                                         return c >= 32 && c != 127;
                                     }))
                    {
                        return false;
                    }
                }
                else
                {
                    return false;
                }
            }
        }
    }
    std::string extra;
    if (input >> extra)
    {
        return false;
    }
    output = std::move(state);
    return true;
}

LobbyClient::LobbyClient(std::string url) : LobbyClient(std::move(url), TcpSettings{})
{
}

LobbyClient::LobbyClient(std::string _url, TcpSettings _settings)
    : m_url(std::move(_url)), tcpSettings(_settings), m_worker(&LobbyClient::Run, this)
{
}

LobbyClient::~LobbyClient()
{
    // 停止フラグの公開後に待機を解除し、ソケット所有スレッドが終了してから破棄する。
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }

    m_wake.notify_one();
    m_worker.join();
}

std::uint64_t LobbyClient::Submit(Command command, std::string _payload)
{
    std::uint64_t commandId;

    {
        std::lock_guard lock(m_mutex);

        if (IsTcp())
        {
            if (command == Command::Leave)
            {
                // 退出・再参加を優先し、旧接続で積んだチャットやReadyを次の接続へ持ち越さない。
                m_commands.clear();
            }
            else if (command == Command::Open)
            {
                // 退出・再参加を優先し、旧接続で積んだチャットやReadyを次の接続へ持ち越さない。
                m_commands.clear();
            }
        }

        // 0は未受付。停止中は受け付けず、キュー長と通信上の要求IDの上限も守る。
        if (m_stop)
        {
            return 0;
        }

        if (m_commands.size() >= 64)
        {
            return 0;
        }

        if (m_nextCommand >= UINT32_MAX)
        {
            return 0;
        }

        std::string chatMessageId;
        if (command == Command::Chat)
        {
            if (!m_state.isConnected)
            {
                // JOIN前にはサーバー管理の送信者名が未確定なので投稿を受け付けない。
                return 0;
            }

            if (isChatPending)
            {
                // 保存結果が不明な投稿を別IDで重複登録しないよう、応答を待つ。
                return 0;
            }

            const auto identity = UserIdUtility::Create();
            if (!UserIdUtility::IsValid(identity))
            {
                // 重複判定に使う一意IDを生成できなければ、投稿を送信しない。
                return 0;
            }

            chatMessageId = UserIdUtility::ToString(identity);
            std::erase(chatMessageId, '-');
            isChatPending = true;
            m_state.isChatPending = true;
            ++m_state.revision;
        }

        commandId = ++m_nextCommand;
        m_commands.push_back({command, commandId, std::move(_payload), std::move(chatMessageId)});
    }

    m_wake.notify_one();
    return commandId;
}

LobbyClient::State LobbyClient::Snapshot() const
{
    // 描画側へコピーを渡し、通信ワーカーが更新中のコンテナを直接参照させない。
    std::lock_guard lock(m_mutex);
    return m_state;
}

void LobbyClient::Publish(State state)
{
    // 表示が前回の状態と区別できるよう、ワーカー側の処理状況と更新番号をまとめてコピーする。
    std::lock_guard lock(m_mutex);
    state.revision = m_state.revision + 1;
    state.completedCommand = m_completedCommand;
    state.isChatPending = isChatPending;
    m_state = std::move(state);
}

void LobbyClient::Run()
{
    if (IsTcp())
    {
        RunTcp();

        // TCPワーカーが終わった後に、同じURLでHTTP処理を始めないため終了する。
        return;
    }

    Url url;
    const bool validUrl = ParseUrl(m_url, url);
    std::string token;
    bool active = false;
    for (;;)
    {
        Command command = Command::Open;
        std::uint64_t commandId = 0;
        bool hasCommand = false;
        {
            std::unique_lock lock(m_mutex);
            // コマンドで即座に起床し、操作がなければ最大500ms待ってから状態を取得する。
            m_wake.wait_for(lock, std::chrono::milliseconds(500),
                            [this]
                            {
                                return m_stop || !m_commands.empty();
                            });
            if (m_stop)
            {
                // 退出のHTTP要求が終わるまで、描画側との共有ロックを保持しない。
                lock.unlock();
                if (!token.empty())
                {
                    std::string ignored;
                    bool unauthorized = false;
                    DWORD error = 0;
                    Request(url, L"POST", L"/leave", token, ignored, unauthorized, error);
                }
                return;
            }
            if (!m_commands.empty())
            {
                command = m_commands.front().command;
                commandId = m_commands.front().id;
                m_commands.pop_front();
                hasCommand = true;
            }
        }
        // ロビーを開いている間だけ、操作がなくてもサーバーの割り当てや試合結果を確認する。
        if (!hasCommand)
        {
            if (!active)
            {
                continue;
            }
        }
        State state;
        std::string response;
        bool unauthorized = false;
        DWORD error = 0;
        bool success = validUrl;
        {
            bool isOpenRequested = false;
            // 初回のOpenでセッションを作り、以後の操作と状態取得に同じトークンを使う。
            if (hasCommand)
            {
                if (command == Command::Open)
                {
                    isOpenRequested = true;
                }
            }
            if (isOpenRequested)
            {
                state.phase = Phase::Connecting;
                Publish(state);
                active = true;
                if (token.empty())
                {
                    // URLが有効な場合だけセッションを作り、成功後にトークンを検証する。
                    if (success)
                    {
                        success = Request(url, L"POST", L"/session", {}, response, unauthorized, error);
                    }
                    if (success)
                    {
                        success = Hex(response, 64);
                    }
                    if (success)
                    {
                        token = std::move(response);
                    }
                }
            }
            else if (hasCommand)
            {
                const wchar_t* endpoint = L"/leave";
                if (command == Command::Ready)
                {
                    endpoint = L"/ready";
                }
                else if (command == Command::Cancel)
                {
                    endpoint = L"/cancel";
                }
                else if (command == Command::Rejoin)
                {
                    endpoint = L"/rejoin";
                }

                // トークンがある場合だけ操作を送り、送信成功後に応答を検証する。
                if (success)
                {
                    success = !token.empty();
                }
                if (success)
                {
                    success = Request(url, L"POST", endpoint, token, response, unauthorized, error);
                }
                if (success)
                {
                    success = response == "OK";
                }
            }
        }
        // 直前の処理に失敗した場合は状態取得も解析も行わない。
        if (success)
        {
            success = !token.empty();
        }
        if (success)
        {
            success = Request(url, L"GET", L"/state", token, response, unauthorized, error);
        }
        if (success)
        {
            success = ParseState(response, state);
        }
        if (!success)
        {
            state = {};
            state.phase = Phase::Failed;
            // 認証失効と、サーバーが再参加を拒否した409を、再参加権がなくなった状態としてUIへ渡す。
            state.associationExpired = unauthorized || (hasCommand && command == Command::Rejoin && error == 409);
            if (validUrl)
            {
                state.message = "Lobby request failed (code " + std::to_string(error) + "). Open the lobby to retry.";
            }
            else
            {
                state.message = "Lobby URL requires HTTPS (HTTP is allowed only on loopback).";
            }
            active = false;
            if (unauthorized)
            {
                token.clear();
            }
        }
        else if (hasCommand)
        {
            active = command != Command::Leave;
        }
        if (hasCommand)
        {
            m_completedCommand = commandId;
        }
        Publish(std::move(state));
    }
}
