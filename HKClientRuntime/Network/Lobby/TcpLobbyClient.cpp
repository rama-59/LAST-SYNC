#include "12-Network/SocketPlatform.h"
#include "LobbyClient.h"
#include "LobbyProtocol.h"
#include "TlsLobbyStream.h"
#include "ReplayTransfer.h"
#include "HKGameShared/World/Map/MapDownloadCache.h"
#include "HKGameShared/World/Map/MapCatalog.h"

#include <chrono>
#include <memory>
#include <optional>
#include <utility>

#pragma comment(lib, "ws2_32.lib")

namespace
{
    using Clock = std::chrono::steady_clock;
    using namespace LobbyProtocol;

    // ソケットは通信ワーカーだけが所有する。描画スレッドにはハンドルを渡さず、
    // コマンドとスナップショットだけを交換することで、切断と描画の競合を避ける。
    class TcpSocket final
    {
    public:
        TcpSocket() = default;
        TcpSocket(const TcpSocket&) = delete;
        TcpSocket& operator=(const TcpSocket&) = delete;

        ~TcpSocket()
        {
            Reset();
        }

        void Reset(SocketHandle _value = INVALID_SOCKET_HANDLE)
        {
            if (value != INVALID_SOCKET_HANDLE)
            {
                CloseSocket(value);
            }
            value = _value;
        }

        SocketHandle value = INVALID_SOCKET_HANDLE;
    };

    bool SendTlsOutput(TlsLobbyStream& _stream, SocketHandle _socket)
    {
        const auto output = _stream.PendingOutput();
        if (output.empty())
        {
            // 認証トークン・暗号文の送信待ちがなければsendを呼ばない。
            return true;
        }
        const int sentByteCount =
            send(_socket, reinterpret_cast<const char*>(output.data()), static_cast<int>(output.size()), 0);
        if (sentByteCount > 0)
        {
            // 部分送信でも暗号化し直さず、SSPIが生成した同じレコードの続きを保持する。
            return _stream.ConsumeOutput(static_cast<std::size_t>(sentByteCount));
        }
        const int socketError = GetSocketError();
        if (sentByteCount < 0)
        {
            if (socketError == WSAEWOULDBLOCK)
            {
                // 次の書き込み可能通知まで、現在の暗号文を変更しない。
                return true;
            }
        }
        _stream.FailSocket(socketError);
        return false;
    }

    template <class Stop>
    bool EstablishTls(TlsLobbyStream& _stream, SocketHandle _socket, const std::string& _host, std::uint32_t _timeout,
                      Stop _isCanceled)
    {
        if (!_stream.Start(_host, _timeout))
        {
            // 資格情報や対象名が無効なため、JOINを送れる状態ではない。
            return false;
        }
        while (!_stream.IsEstablished())
        {
            if (!_stream.CheckProgress(_isCanceled()))
            {
                // 期限切れ・再接続・退出・ワーカー終了時には認証リソースを解放して戻る。
                return false;
            }
            fd_set readable;
            fd_set writable;
            FD_ZERO(&readable);
            FD_ZERO(&writable);
            FD_SET(_socket, &readable);
            if (!_stream.PendingOutput().empty())
            {
                FD_SET(_socket, &writable);
            }
            timeval delay{0, 25000};
            if (select(0, &readable, &writable, nullptr, &delay) < 0)
            {
                _stream.FailSocket(GetSocketError());
                return false;
            }
            if (FD_ISSET(_socket, &writable))
            {
                if (!SendTlsOutput(_stream, _socket))
                {
                    return false;
                }
            }
            if (FD_ISSET(_socket, &readable))
            {
                std::uint8_t bytes[16384];
                const int count = recv(_socket, reinterpret_cast<char*>(bytes), sizeof(bytes), 0);
                if (count == 0)
                {
                    _stream.NotifyEof();
                    return false;
                }
                if (count < 0)
                {
                    const int socketError = GetSocketError();
                    if (socketError != WSAEWOULDBLOCK)
                    {
                        _stream.FailSocket(socketError);
                        return false;
                    }
                }
                else if (!_stream.FeedCiphertext({bytes, static_cast<std::size_t>(count)}))
                {
                    // 証明書・暗号化レコードの検証失敗を、そのまま呼び出し元へ返す。
                    return false;
                }
            }
        }
        // 最終SSPI呼び出し中に届いたキャンセル・期限切れも、JOINより先に確認する。
        return _stream.CheckProgress(_isCanceled());
    }

    template <class Stop>
    void ShutdownTls(TlsLobbyStream& _stream, SocketHandle _socket, std::uint32_t _timeout, Stop _isStopped)
    {
        if (!_stream.BeginShutdown())
        {
            // 送信途中や未認証の接続は、古い操作を流し直さずソケットごと破棄する。
            return;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(_timeout);
        while (!_stream.PendingOutput().empty())
        {
            if (_isStopped())
            {
                // ワーカー破棄を終了通知の送信待ちで遅らせない。
                return;
            }
            if (Clock::now() >= deadline)
            {
                // 相手が読まない場合も、終了待ちを有限時間で打ち切る。
                return;
            }
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(_socket, &writable);
            timeval delay{0, 25000};
            const int selected = select(0, nullptr, &writable, nullptr, &delay);
            if (selected < 0)
            {
                return;
            }
            if (selected > 0)
            {
                if (!SendTlsOutput(_stream, _socket))
                {
                    return;
                }
            }
        }
    }

    /**
     * @brief URLのポートを使ってTCP接続します。LAN指定時もTLSの照合名は変更しません。
     * @param[out] _socket 接続済みソケットです。
     * @param[in] _url ロビーの認証対象URLです。
     * @param[in] _lanHost 空欄なら通常経路、指定時は検証済みのLAN IPv4です。
     * @param[in] _timeout 接続期限のミリ秒です。
     * @param[in] _isStopped 中止要求の確認処理です。
     * @return 接続に成功した場合はtrueです。
     */
    template <class Stop>
    bool Connect(TcpSocket& _socket, const std::string& _url, const std::string& _lanHost,
                 std::uint32_t _timeout, Stop _isStopped)
    {
        std::string host;
        std::uint16_t port = 0;
        if (!ParseEndpoint(_url, host, port))
        {
            // 接続先を確定できないため、DNS問い合わせもソケット生成も行わない。
            return false;
        }
        if (!_lanHost.empty())
        {
            host = _lanHost;
        }

        const auto deadline = Clock::now() + std::chrono::milliseconds(_timeout);
        ADDRINFOEXW hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        ADDRINFOEXW* resolvedAddresses = nullptr;
        OVERLAPPED operation{};
        operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation.hEvent)
        {
            // 非同期DNSの完了を待つ手段がないため、問い合わせを開始しない。
            return false;
        }

        const auto closeEvent = [](void* _event) { CloseHandle(_event); };
        const std::unique_ptr<void, decltype(closeEvent)> event(operation.hEvent, closeEvent);
        HANDLE cancellation = nullptr;
        const std::wstring wideHost(host.begin(), host.end());
        const auto service = std::to_wstring(port);
        timeval resolveTimeout{static_cast<long>(_timeout / 1000), static_cast<long>((_timeout % 1000) * 1000)};
        int resolveResult = GetAddrInfoExW(wideHost.c_str(), service.c_str(), NS_DNS, nullptr, &hints,
                                           &resolvedAddresses, &resolveTimeout, &operation, nullptr, &cancellation);
        if (resolveResult == WSA_IO_PENDING)
        {
            while (WaitForSingleObject(operation.hEvent, 25) == WAIT_TIMEOUT)
            {
                if (_isStopped())
                {
                    GetAddrInfoExCancel(&cancellation);
                    // キャンセルも非同期なので、完了通知まではOVERLAPPEDと結果領域を生かす。
                    // 先にreturnするとWinsockが破棄済みのスタック領域へ書き込む恐れがある。
                    WaitForSingleObject(operation.hEvent, INFINITE);
                    break;
                }

                if (Clock::now() >= deadline)
                {
                    GetAddrInfoExCancel(&cancellation);
                    // キャンセルも非同期なので、完了通知まではOVERLAPPEDと結果領域を生かす。
                    // 先にreturnするとWinsockが破棄済みのスタック領域へ書き込む恐れがある。
                    WaitForSingleObject(operation.hEvent, INFINITE);
                    break;
                }
            }
            resolveResult = GetAddrInfoExOverlappedResult(&operation);
        }
        const std::unique_ptr<ADDRINFOEXW, decltype(&FreeAddrInfoExW)> addresses(resolvedAddresses, FreeAddrInfoExW);
        if (resolveResult != 0)
        {
            // DNS解決に失敗しており、有効な接続候補を使用できない。
            return false;
        }

        if (_isStopped())
        {
            // 終了要求を優先し、新しい接続処理へ進まない。
            return false;
        }

        if (Clock::now() >= deadline)
        {
            // 接続処理の共通期限に達したため、次の処理を開始しない。
            return false;
        }

        for (auto* address = resolvedAddresses; address && !_isStopped(); address = address->ai_next)
        {
            _socket.Reset(socket(address->ai_family, address->ai_socktype, address->ai_protocol));
            if (_socket.value == INVALID_SOCKET_HANDLE)
            {
                // この候補のソケットを作れなかったため、次の候補を試す。
                continue;
            }

            if (!SetSocketNonBlocking(_socket.value))
            {
                // 非同期送受信に設定できなかったため、この候補を使わない。
                continue;
            }

            if (connect(_socket.value, address->ai_addr, static_cast<int>(address->ai_addrlen)) == 0)
            {
                // 即時に接続できた場合、書き込み可能通知を待つ必要はない。
                return true;
            }

            if (GetSocketError() != WSAEWOULDBLOCK)
            {
                // 接続処理中以外のエラーはこの候補の失敗なので、次の候補へ進む。
                continue;
            }

            while (Clock::now() < deadline && !_isStopped())
            {
                fd_set writable, errors;
                FD_ZERO(&writable);
                FD_SET(_socket.value, &writable);
                FD_ZERO(&errors);
                FD_SET(_socket.value, &errors);
                timeval delay{0, 25000};
                const int selected = select(0, nullptr, &writable, &errors, &delay);
                if (selected < 0)
                {
                    break;
                }
                if (selected > 0)
                {
                    int error = 0;
                    int length = sizeof(error);
                    if (getsockopt(_socket.value, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) == 0)
                    {
                        if (error == 0)
                        {
                            if (FD_ISSET(_socket.value, &writable))
                            {
                                // 書き込み可能だけでは成功とは限らないため、SO_ERRORも確認して確定する。
                                return true;
                            }
                        }
                    }
                    break;
                }
            }
        }
        _socket.Reset();
        // すべての候補の失敗、または共通期限の到達により、使える接続が残っていない。
        return false;
    }

    bool ApplyPhase(ByteReader& _reader, LobbyClient::State& _state)
    {
        std::string text;
        LobbyClient::State parsed;
        if (!ReadString(_reader, text, 2048))
        {
            // 状態文字列を読み取れないため、現在の状態を保持する。
            return false;
        }

        if (!LobbyClient::ParseState(text, parsed))
        {
            // 状態と接続先の契約を検証できないため、現在の状態を保持する。
            return false;
        }

        _state.phase = parsed.phase;
        _state.host = std::move(parsed.host);
        _state.port = parsed.port;
        _state.joinIdentity = parsed.joinIdentity;
        _state.matchId = std::move(parsed.matchId);
        _state.message = std::move(parsed.message);
        return true;
    }

    bool ReadQueueStatus(ByteReader& _reader, LobbyClient::State& _state)
    {
        _state.readyCountByMode.reset();
        _state.forceStartDeadline.reset();
        if (_reader.GetRemainingSize() == 0)
        {
            // 旧ロビーからは従来の人数と状態だけが届く。
            return true;
        }

        std::array<std::uint32_t, LobbyClient::MATCH_MODE_COUNT> readyCounts{};
        std::uint64_t totalReady = 0;
        for (std::uint32_t& ready : readyCounts)
        {
            if (!_reader.ReadUInt32(ready))
            {
                return false;
            }
            totalReady += ready;
        }
        if (totalReady > _state.participantCount)
        {
            return false;
        }

        std::uint32_t remainingMilliseconds = 0;
        if (!_reader.ReadUInt32(remainingMilliseconds))
        {
            return false;
        }
        if (remainingMilliseconds != NO_FORCE_START)
        {
            if (_state.phase != LobbyClient::Phase::Queued)
            {
                return false;
            }
            // サーバーとPCの時計がずれていても、受信後は単調時計で残り時間を進める。
            _state.forceStartDeadline = Clock::now() + std::chrono::milliseconds(remainingMilliseconds);
        }
        _state.readyCountByMode = readyCounts;
        return true;
    }
} // namespace

// ロビーへ参加し、操作応答と自発通知を同じストリームから読む。対戦接続の成立後はロビー側だけを閉じる。
void LobbyClient::RunTcp()
{
    using namespace LobbyProtocol;
    if (!tcpSettings.lanHost.empty()
        && (!m_url.starts_with("tls://") || !IsAllowedLanHost(tcpSettings.lanHost)))
    {
        State failure;
        failure.phase = Phase::Failed;
        failure.message = "LAN routing requires a TLS lobby and a private IPv4 address.";
        Publish(std::move(failure));
        return;
    }
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
    {
        State failure;
        failure.phase = Phase::Failed;
        failure.message = "TCP initialization failed.";
        Publish(std::move(failure));

        // Winsockを初期化できていないため、通信ループへ入らず失敗状態だけを公開する。
        return;
    }

    struct WinsockScope
    {
        ~WinsockScope()
        {
            WSACleanup();
        }
    } winsock;

    TcpSocket socket;
    TlsLobbyStream secureStream;
    const bool isTls = m_url.starts_with("tls://");
    FrameDecoder decoder;
    State state;
    // マップの取得途中は試合IDに結び付ける。送信キューと同様に、この接続を閉じるときに破棄する。
    MapDownloadCache::Manifest mapManifest;
    std::string mapBytes, mapMatch;
    ReplayTransfer replay;
    std::deque<std::vector<std::uint8_t>> outgoingFrames;
    std::size_t sendOffset = 0;
    std::optional<PendingCommand> pendingCommand;
    std::optional<PendingCommand> unconfirmedChat;
    std::string chatSenderName;
    bool isChatRetryPending = false;
    // 操作の応答待ち・最後の正常受信・先頭フレームの送信待ちを別々に測る。
    auto commandStarted = Clock::now();
    auto lastReceived = Clock::now();
    auto sendStarted = Clock::now();
    const auto isStopped = [this] {
        std::lock_guard lock(m_mutex);
        return m_stop;
    };

    const auto isConnectionCanceled = [this] {
        std::lock_guard lock(m_mutex);
        if (m_stop)
        {
            return true;
        }
        if (m_commands.empty())
        {
            return false;
        }
        if (m_commands.front().command == Command::Leave)
        {
            return true;
        }
        return m_commands.front().command == Command::Open;
    };

    // 接続単位の受信途中・送信途中・応答待ちをまとめて破棄し、再接続へ持ち越さない。
    const auto clearConnection = [&](bool _isGraceful = false) {
        if (_isGraceful)
        {
            if (isTls)
            {
                if (socket.value != INVALID_SOCKET_HANDLE)
                {
                    ShutdownTls(secureStream, socket.value, tcpSettings.tlsShutdownTimeoutMilliseconds, isStopped);
                }
            }
        }
        secureStream.Reset();
        socket.Reset();
        decoder.Reset();
        outgoingFrames.clear();
        sendOffset = 0;
        pendingCommand.reset();
        isChatRetryPending = false;
        mapBytes.clear();mapMatch.clear();mapManifest={};
    };

    const auto finishChat = [&] {
        unconfirmedChat.reset();
        chatSenderName.clear();
        isChatRetryPending = false;
        std::lock_guard lock(m_mutex);
        isChatPending = false;
    };

    // Readyと未送信キューは破棄する。送信済みで保存結果が不明な投稿だけID付きで保持する。
    const auto fail = [&](const std::string& _message) {
        clearConnection();
        state = {};
        state.phase = Phase::Failed;
        state.message = _message;
        {
            std::lock_guard lock(m_mutex);
            m_completedCommand = m_nextCommand;
            m_commands.clear();
            if (!unconfirmedChat)
            {
                // まだ送信していなければ、再接続後に確認する保存結果はない。
                isChatPending = false;
            }
        }
        Publish(state);
    };
    const auto enqueue = [&](const ByteWriter& _body) {
        if (outgoingFrames.size() >= 64)
        {
            // 送信停滞中にメモリ使用量が増え続けないよう、新たな蓄積を拒否する。
            return false;
        }

        // 空のキューへ初めて積む時点から、先頭フレームの送信期限を測る。
        if (outgoingFrames.empty())
        {
            sendStarted = Clock::now();
        }
        outgoingFrames.push_back(Frame(_body));
        return true;
    };

    while (!isStopped())
    {
        std::optional<PendingCommand> command;
        {
            std::unique_lock lock(m_mutex);

            // 未接続で操作もない間は、終了要求または新しい操作を短時間待つ。
            if (socket.value == INVALID_SOCKET_HANDLE)
            {
                if (m_commands.empty())
                {
                    m_wake.wait_for(lock, std::chrono::milliseconds(25),
                                    [this] { return m_stop || !m_commands.empty(); });
                }
            }

            // 終了要求が届いたので、新しい通信処理を開始せずワーカーを終了する。
            if (m_stop)
            {
                break;
            }

            // 通常操作は一件ずつ応答を待つ。退出・再接続だけは古い応答待ちを追い越す。
            if (!m_commands.empty())
            {
                if (!pendingCommand)
                {
                    command = std::move(m_commands.front());
                    m_commands.pop_front();
                }
                else if (m_commands.front().command == Command::Leave)
                {
                    command = std::move(m_commands.front());
                    m_commands.pop_front();
                }
                else if (m_commands.front().command == Command::Open)
                {
                    command = std::move(m_commands.front());
                    m_commands.pop_front();
                }
            }
        }
        if (command)
        {
            const auto requestId = static_cast<std::uint32_t>(command->id);
            if (command->command == Command::Leave)
            {
                // サーバーはEOFでも退出を確定する。応答待ちを打ち切り、退出操作を優先する。
                clearConnection(true);
                finishChat();
                state = {};
                m_completedCommand = command->id;
                Publish(state);
                continue;
            }

            // 新規参加として作り直し、前のReady・名前・履歴を引き継がない。
            if (command->command == Command::Open)
            {
                clearConnection();
                state = {};
                state.phase = Phase::Connecting;
                Publish(state);
                const auto name = UserNamePolicy::NormalizeRequestedName(command->payload);
                if (unconfirmedChat)
                {
                    if (chatSenderName != name)
                    {
                        // 名前を変更した参加では、以前の名前の未確認投稿を自動送信しない。
                        finishChat();
                    }
                }
                else
                {
                    // Openが未送信Chatを追い越した場合、そのキューの送信待ちを解除する。
                    finishChat();
                }

                // UI以外の呼び出し元でも、登録できない名前をサーバーへ送らない。
                if (!UserNamePolicy::ValidateRequestedName(name))
                {
                    fail("Enter a valid player name before joining.");
                    continue;
                }

                // TCP接続がないためJOINを送れない。次の明示的な再接続操作を待つ。
                if (!Connect(socket, m_url, tcpSettings.lanHost, tcpSettings.connectTimeoutMilliseconds,
                             isConnectionCanceled))
                {
                    if (isConnectionCanceled())
                    {
                        // 退出・再接続の要求をfailのキュー破棄で消さず、次の周回で処理する。
                        clearConnection();
                        continue;
                    }
                    fail("Could not connect to the TCP lobby.");
                    continue;
                }
                if (isTls)
                {
                    std::string verificationHost;
                    std::uint16_t verificationPort = 0;
                    if (!ParseEndpoint(m_url, verificationHost, verificationPort))
                    {
                        fail("Invalid TLS lobby endpoint.");
                        continue;
                    }
                    if (!EstablishTls(secureStream, socket.value, verificationHost,
                                      tcpSettings.tlsHandshakeTimeoutMilliseconds, isConnectionCanceled))
                    {
                        // システム検証の具体的な結果を表示し、平文での再接続は行わない。
                        const auto tlsError = secureStream.GetError();
                        if (tlsError.reason == TlsLobbyStream::FAILURE::CANCELED)
                        {
                            // キャンセル原因となったLeave/Openは、そのまま操作キューに残す。
                            clearConnection();
                            continue;
                        }
                        if (secureStream.IsPeerClosed())
                        {
                            ShutdownTls(secureStream, socket.value, tcpSettings.tlsShutdownTimeoutMilliseconds,
                                        isStopped);
                        }
                        fail(tlsError.Describe());
                        continue;
                    }
                }
                lastReceived = Clock::now();
                auto body = MakeMessage(MESSAGE::JOIN, JOIN_WITH_QUEUE_STATUS);
                WriteString(body, name);
                enqueue(body);
                pendingCommand = command;
                commandStarted = Clock::now();
            }

            // JOIN前や切断後には参加IDがないため、この操作を送信しない。
            else
            {
                bool isLobbyDisconnected = false;
                // 各条件を元の順序で確認し、成立した場合だけ後続の本処理へ進む。
                if (socket.value == INVALID_SOCKET_HANDLE)
                {
                    isLobbyDisconnected = true;
                }
                else if (!state.isConnected)
                {
                    isLobbyDisconnected = true;
                }
                if (isLobbyDisconnected)
                {
                    fail("Lobby disconnected. Reconnect before sending commands.");
                    continue;
                }
                else
                {
                    MESSAGE type;
                    switch (command->command)
                    {
                    case Command::Ready:
                        type = MESSAGE::SET_READY;
                        if (!command->payload.empty())
                        {
                            if (command->payload.size() != 1 || command->payload[0] < '1' || command->payload[0] > '5')
                            {
                                m_completedCommand = command->id;
                                state.message = "Invalid match mode.";
                                Publish(state);
                                continue;
                            }
                            type = MESSAGE::READY_MODE;
                        }
                        break;
                    case Command::Cancel:
                        type = MESSAGE::SET_READY;
                        break;
                    case Command::Chat:
                        type = MESSAGE::CHAT_SEND;
                        break;
                    case Command::BattleFailed:
                        type = MESSAGE::BATTLE_JOIN_FAILED;
                        break;
                    case Command::BattleSucceeded:
                        type = MESSAGE::BATTLE_JOIN_SUCCEEDED;
                        break;
                    case Command::MapManifest:
                        type = MESSAGE::MAP_MANIFEST_REQUEST;
                        break;
                    case Command::MapChunk:
                        type = MESSAGE::MAP_CHUNK_REQUEST;
                        break;
                    case Command::ReplayManifest:
                    {
                        state.isReplayReady = false;
                        state.isReplayDownloadFailed = false;
                        state.replayPath.clear();
                        state.replayError.clear();
                        state.replayReceivedBytes = state.replayTotalBytes = 0;
                        const bool isTrusted = isTls || m_url.starts_with("tcp://127.0.0.1:") ||
                            m_url.starts_with("tcp://[::1]:");
                        if (!isTrusted || !replay.Begin(command->payload))
                        {
                            state.isReplayDownloadFailed = true;
                            state.replayError = "Replay download requires a trusted connection and valid match credentials.";
                            m_completedCommand = command->id;
                            Publish(state);
                            continue;
                        }
                        Publish(state);
                        type = MESSAGE::REPLAY_MANIFEST_REQUEST;
                        break;
                    }
                    case Command::ReplayChunk:
                        if (command->payload != replay.payload || replay.size == 0)
                        {
                            m_completedCommand = command->id;
                            Publish(state);
                            continue;
                        }
                        type = MESSAGE::REPLAY_CHUNK_REQUEST;
                        break;
                    default:
                        m_completedCommand = command->id;
                        Publish(state);
                        continue;
                    }
                    auto body = MakeMessage(type, requestId);
                    if (type == MESSAGE::READY_MODE)
                    {
                        body.WriteUInt8(static_cast<std::uint8_t>(command->payload[0] - '0'));
                    }
                    else if (type == MESSAGE::SET_READY)
                    {
                        std::uint8_t readyValue = 0;
                        if (command->command == Command::Ready)
                        {
                            readyValue = 1;
                        }
                        body.WriteUInt8(readyValue);
                    }
                    else
                    {
                        if (type == MESSAGE::CHAT_SEND)
                        {
                            // 本文より先に固定の投稿IDを送り、保存済みの再送を識別させる。
                            WriteString(body, command->chatMessageId);
                        }
                        if (type == MESSAGE::REPLAY_MANIFEST_REQUEST || type == MESSAGE::REPLAY_CHUNK_REQUEST)
                        {
                            WriteString(body, replay.matchId);
                            WriteString(body, replay.token);
                            if (type == MESSAGE::REPLAY_CHUNK_REQUEST)
                            {
                                body.WriteUInt32(static_cast<std::uint32_t>(replay.bytes.size()));
                            }
                        }
                        else
                        {
                            WriteString(body, command->payload);
                        }
                        if(type==MESSAGE::MAP_CHUNK_REQUEST) { body.WriteUInt32(static_cast<std::uint32_t>(mapBytes.size())); }
                    }

                    // 空白だけの本文や上限超過は送らない。UI以外からの投入も同じ基準で守る。
                    if (type == MESSAGE::CHAT_SEND)
                    {
                        if (!IsChatValid(command->payload))
                        {
                            finishChat();
                            // 無効な投稿は送らず、次の入力を受け付けられる状態に戻す。
                            continue;
                        }
                        unconfirmedChat = command;
                        chatSenderName = state.playerName;
                    }

                    // 送信停滞中に古い操作を積み続けないよう、接続を失敗として終了する。
                    if (!enqueue(body))
                    {
                        fail("Lobby send queue overflow.");
                        continue;
                    }

                    // チャットも保存確定ACKを待ち、配信受信だけで送信完了と見なさない。
                    pendingCommand = command;
                    commandStarted = Clock::now();
                }
            }
        }

        // 退出・接続失敗の直後はソケット監視ができないため、操作待ちへ戻る。
        if (socket.value == INVALID_SOCKET_HANDLE)
        {
            continue;
        }
        if (isTls)
        {
            if (!secureStream.CheckProgress(isStopped()))
            {
                // 後続ハンドシェイク中も、描画ワーカーとは独立した期限で停止できる。
                if (!secureStream.HasPlaintext())
                {
                    if (secureStream.IsPeerClosed())
                    {
                        ShutdownTls(secureStream, socket.value, tcpSettings.tlsShutdownTimeoutMilliseconds, isStopped);
                    }
                    fail(secureStream.GetError().Describe());
                    continue;
                }
                // 終了通知と一緒に受信済みの平文がある場合は、移動完了応答を先に処理する。
            }
        }

        fd_set readable, writable;
        FD_ZERO(&readable);
        FD_SET(socket.value, &readable);
        FD_ZERO(&writable);

        // 送信物がある場合だけ書き込み可能状態を監視し、空回りを防ぐ。
        if (!outgoingFrames.empty())
        {
            if (!isTls)
            {
                FD_SET(socket.value, &writable);
            }
            else if (secureStream.IsEstablished())
            {
                FD_SET(socket.value, &writable);
            }
        }
        if (isTls)
        {
            if (!secureStream.PendingOutput().empty())
            {
                FD_SET(socket.value, &writable);
            }
        }
        timeval delay{0, 25000};

        // 監視に失敗したソケットは再利用せず、同じループで送受信しない。
        if (select(0, &readable, &writable, nullptr, &delay) < 0)
        {
            fail("Lobby TCP socket error.");
            continue;
        }
        if (FD_ISSET(socket.value, &writable))
        {
            if (isTls)
            {
                if (secureStream.PendingOutput().empty())
                {
                    if (!outgoingFrames.empty())
                    {
                        // 平文の進捗と暗号文の部分送信位置は別々に管理する。
                        const auto& bytes = outgoingFrames.front();
                        sendOffset +=
                            secureStream.QueuePlaintext(std::span<const std::uint8_t>(bytes).subspan(sendOffset));
                        if (secureStream.HasFailed())
                        {
                            fail(secureStream.GetError().Describe());
                            continue;
                        }
                    }
                }
                if (!SendTlsOutput(secureStream, socket.value))
                {
                    fail(secureStream.GetError().Describe());
                    continue;
                }
                if (secureStream.PendingOutput().empty())
                {
                    if (!outgoingFrames.empty())
                    {
                        if (sendOffset == outgoingFrames.front().size())
                        {
                            // 最後の暗号文まで送信できてから、対応するロビーフレームを除去する。
                            outgoingFrames.pop_front();
                            sendOffset = 0;
                            sendStarted = Clock::now();
                        }
                    }
                }
            }
            else if (!outgoingFrames.empty())
            {
                const auto& bytes = outgoingFrames.front();
                const int sentByteCount = send(socket.value, reinterpret_cast<const char*>(bytes.data() + sendOffset),
                                               static_cast<int>(bytes.size() - sendOffset), 0);

                // sendが一部だけを受け付けた場合は、次回その続きから送る。
                if (sentByteCount > 0)
                {
                    sendOffset += sentByteCount;

                    // 一つのフレームを送り終えた時だけ除去し、次のフレームの期限を開始する。
                    if (sendOffset == bytes.size())
                    {
                        outgoingFrames.pop_front();
                        sendOffset = 0;
                        sendStarted = Clock::now();
                    }
                }

                // 一時的な送信待ち以外は回復不能なので、現在の接続を終了する。
                else
                {
                    if (sentByteCount == 0)
                    {
                        fail("Lobby TCP send failed.");
                        continue;
                    }

                    if (GetSocketError() != WSAEWOULDBLOCK)
                    {
                        fail("Lobby TCP send failed.");
                        continue;
                    }
                }
            }
        }
        bool isTransferred = false;
        bool isChatSaveFailed = false;
        bool hasReadableData = FD_ISSET(socket.value, &readable) != 0;
        if (isTls)
        {
            if (secureStream.HasPlaintext())
            {
                // 最終認証トークンと一緒に受信した平文も、新しいTCP受信を待たず処理する。
                hasReadableData = true;
            }
        }
        if (hasReadableData)
        {
            std::vector<std::uint8_t> receivedBytes;
            bool shouldReceiveSocket = FD_ISSET(socket.value, &readable) != 0;
            if (isTls)
            {
                if (secureStream.HasPlaintext())
                {
                    // バッファ済みの平文をTCPのEOF判定より先に公開する。
                    shouldReceiveSocket = false;
                }
            }
            if (shouldReceiveSocket)
            {
                std::uint8_t buffer[16384];
                const int receivedByteCount = recv(socket.value, reinterpret_cast<char*>(buffer), sizeof(buffer), 0);

                // recvの0は相手の正常切断。無通信タイムアウトを待つ必要はない。
                if (receivedByteCount == 0)
                {
                    if (isTls)
                    {
                        secureStream.NotifyEof();
                        fail(secureStream.GetError().Describe());
                    }
                    else
                    {
                        fail("Lobby disconnected by server.");
                    }
                    continue;
                }

                // 一時的に読めなくなった場合は次回へ持ち越し、それ以外は切断として扱う。
                if (receivedByteCount < 0)
                {
                    if (GetSocketError() != WSAEWOULDBLOCK)
                    {
                        fail("Lobby TCP receive failed.");
                    }
                    continue;
                }
                if (isTls)
                {
                    if (!secureStream.FeedCiphertext({buffer, static_cast<std::size_t>(receivedByteCount)}))
                    {
                        fail(secureStream.GetError().Describe());
                        continue;
                    }
                }
                else
                {
                    receivedBytes.assign(buffer, buffer + receivedByteCount);
                }
            }
            if (isTls)
            {
                // TLSレコード境界を取り除いた後のバイト列だけを既存フレーム復元器へ渡す。
                receivedBytes = secureStream.TakePlaintext();
            }
            const bool isValid = decoder.Feed(receivedBytes, [&](std::span<const std::uint8_t> _body) {
                if (isTransferred)
                {
                    // 移動完了ACKと最後の人数通知が同時受信される場合がある。
                    // 完了後の通知で接続中へ戻さないため、残りのフレームは処理せず消費する。
                    return true;
                }

                ByteReader reader(_body);
                std::uint8_t opcode = 0;
                std::uint32_t requestId = 0;
                if (!reader.ReadUInt8(opcode))
                {
                    // 種別が欠けているため、本文の解釈方法を確定できない。
                    return false;
                }

                if (!reader.ReadUInt32(requestId))
                {
                    // 要求IDが欠けているため、通知か操作応答かを確定できない。
                    return false;
                }
                if (requestId == JOIN_WITH_QUEUE_STATUS)
                {
                    if (pendingCommand)
                    {
                        if (pendingCommand->command == Command::Open)
                        {
                            // JOIN専用の通信上のIDを、描画スレッドが待つ操作番号に戻す。
                            requestId = static_cast<std::uint32_t>(pendingCommand->id);
                        }
                    }
                }

                // 受信した変更はコピーへ反映し、本文の終端と操作応答を検証した後で表示側へ公開する。
                State nextState = state;
                const auto type = static_cast<MESSAGE>(opcode);
                switch (type)
                {
                case MESSAGE::REPLAY_MANIFEST:
                {
                    std::string matchId;
                    if (!pendingCommand || pendingCommand->command != Command::ReplayManifest ||
                        requestId != pendingCommand->id || pendingCommand->payload != replay.payload ||
                        !ReadString(reader, matchId, 64) || matchId != replay.matchId ||
                        !ReadString(reader, replay.sha256, 64) || !reader.ReadUInt32(replay.size) ||
                        replay.size == 0 || replay.size > ReplayTransfer::MAX_BYTES ||
                        replay.sha256.size() != 64 ||
                        replay.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
                    {
                        return false;
                    }
                    nextState.replayTotalBytes = replay.size;
                    Submit(Command::ReplayChunk, replay.payload);
                    break;
                }
                case MESSAGE::REPLAY_CHUNK:
                {
                    std::string matchId;
                    std::uint32_t offset = 0;
                    if (!pendingCommand || pendingCommand->command != Command::ReplayChunk ||
                        requestId != pendingCommand->id || pendingCommand->payload != replay.payload ||
                        !ReadString(reader, matchId, 64) || matchId != replay.matchId ||
                        !reader.ReadUInt32(offset) || offset != replay.bytes.size())
                    {
                        return false;
                    }
                    const auto size = reader.GetRemainingSize();
                    if (size == 0 || size > ReplayTransfer::CHUNK_BYTES || replay.bytes.size() + size > replay.size ||
                        (size != ReplayTransfer::CHUNK_BYTES && replay.bytes.size() + size != replay.size))
                    {
                        return false;
                    }
                    std::span<const std::uint8_t> bytes;
                    if (!reader.ReadBytes(bytes, size))
                    {
                        return false;
                    }
                    replay.bytes.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    nextState.replayReceivedBytes = static_cast<std::uint32_t>(replay.bytes.size());
                    if (replay.bytes.size() == replay.size)
                    {
                        nextState.isReplayReady = replay.Commit(nextState.replayError);
                        nextState.isReplayDownloadFailed = !nextState.isReplayReady;
                        if (nextState.isReplayReady)
                        {
                            nextState.replayPath = replay.path.string();
                        }
                    }
                    else
                    {
                        Submit(Command::ReplayChunk, replay.payload);
                    }
                    break;
                }
                case MESSAGE::REPLAY_ERROR:
                    if (!pendingCommand || (pendingCommand->command != Command::ReplayManifest &&
                        pendingCommand->command != Command::ReplayChunk) || requestId != pendingCommand->id ||
                        !ReadString(reader, nextState.replayError, 1024))
                    {
                        return false;
                    }
                    nextState.isReplayDownloadFailed = true;
                    replay.bytes.clear();
                    break;
                case MESSAGE::MAP_MANIFEST: {
                    // 要求番号に加えて試合IDも照合し、以前の割り当ての応答で取得先を差し替えない。
                    if(!pendingCommand || pendingCommand->command!=Command::MapManifest || requestId!=pendingCommand->id || pendingCommand->payload!=mapMatch || nextState.matchId!=mapMatch) { return false; }
                    std::string match;
                    std::uint32_t high=0,low=0;
                    std::uint16_t count=0;
                    if(!ReadString(reader,match,64) || match!=mapMatch || !ReadString(reader,mapManifest.name,96) || !ReadString(reader,mapManifest.sha256,64) || !reader.ReadUInt32(mapManifest.size) || !reader.ReadUInt32(high) || !reader.ReadUInt32(low) || !reader.ReadUInt16(count) || count>16) { return false; }
                    mapManifest.fingerprint=(static_cast<std::uint64_t>(high)<<32)|low;
                    mapManifest.models.clear();
                    for(std::uint16_t i=0;i<count;++i) { std::string model;if(!ReadString(reader,model,192)) { return false; }mapManifest.models.push_back(std::move(model)); }
                    nextState.mapTotalBytes=mapManifest.size;nextState.mapFingerprint=mapManifest.fingerprint;
                    if(!MapDownloadCache::ValidateManifest(mapManifest,nextState.mapError)) { nextState.isMapDownloadFailed=true; }
                    else
                    {
                        // 同じマップがすでにあれば再利用し、見つからない場合だけ分割取得を始める。
                        nextState.mapPath=MapCatalog::FindByFingerprint(mapManifest.fingerprint);
                        nextState.isMapReady=!nextState.mapPath.empty();
                        if(!nextState.isMapReady) { Submit(Command::MapChunk,mapMatch); }
                    }
                    break;
                }
                case MESSAGE::MAP_CHUNK: {
                    if(!pendingCommand || pendingCommand->command!=Command::MapChunk || requestId!=pendingCommand->id || pendingCommand->payload!=mapMatch || nextState.matchId!=mapMatch) { return false; }
                    // 受信済みバイト数と一致する位置からだけ追記し、重複や欠けがあるデータをファイルにしない。
                    std::string match;std::uint32_t offset=0;
                    if(!ReadString(reader,match,64) || match!=mapMatch || !reader.ReadUInt32(offset) || offset!=mapBytes.size()) { return false; }
                    const auto size=reader.GetRemainingSize();
                    if(size==0 || size>3072 || mapBytes.size()+size>mapManifest.size) { return false; }
                    std::span<const std::uint8_t> bytes;
                    if(!reader.ReadBytes(bytes,size)) { return false; }
                    mapBytes.append(reinterpret_cast<const char*>(bytes.data()),bytes.size());
                    nextState.mapReceivedBytes=static_cast<std::uint32_t>(mapBytes.size());
                    if(mapBytes.size()==mapManifest.size)
                    {
                        // 全チャンクを揃えてから内容を検証・保存し、成功時にだけ準備完了を公開する。
                        nextState.isMapReady=MapDownloadCache::Commit(mapBytes,mapManifest,nextState.mapPath,nextState.mapError);
                        nextState.isMapDownloadFailed=!nextState.isMapReady;
                        mapBytes.clear();
                    }
                    else { Submit(Command::MapChunk,mapMatch); }
                    break;
                }
                case MESSAGE::MAP_ERROR:
                    // 現在の取得操作に対する失敗として表示し、受信途中のマップを次回へ持ち越さない。
                    if(!pendingCommand || (pendingCommand->command!=Command::MapManifest && pendingCommand->command!=Command::MapChunk) || requestId!=pendingCommand->id || !ReadString(reader,nextState.mapError,1024)) { return false; }
                    nextState.isMapDownloadFailed=true;mapBytes.clear();break;
                case MESSAGE::SNAPSHOT:
                    if (!ReadString(reader, nextState.playerId, 128))
                    {
                        // 参加IDを読み取れず、この接続の所属を確定できない。
                        return false;
                    }

                    if (nextState.playerId.empty())
                    {
                        // 参加IDのないスナップショットを接続成功として扱わない。
                        return false;
                    }

                    if (!ReadString(reader, nextState.playerName, 80))
                    {
                        // 表示名の長さまたは本文が壊れているため、公開状態を更新しない。
                        return false;
                    }

                    if (!UserNamePolicy::ValidateAssignedName(nextState.playerName))
                    {
                        // サーバー確定名が表示名の契約を満たさないため拒否する。
                        return false;
                    }

                    if (!reader.ReadUInt32(nextState.participantCount))
                    {
                        // 参加人数が欠けた状態を、画面へ通知しない。
                        return false;
                    }

                    if (!reader.ReadUInt32(nextState.readyCount))
                    {
                        // Ready人数が欠けた状態を、画面へ通知しない。
                        return false;
                    }

                    if (nextState.readyCount > nextState.participantCount)
                    {
                        // Ready人数が参加人数を超える矛盾を含むため拒否する。
                        return false;
                    }

                    if (!ApplyPhase(reader, nextState))
                    {
                        // 状態または戦闘接続先を検証できず、安全に遷移できない。
                        return false;
                    }

                    if (!ReadString(reader, nextState.message, 1024))
                    {
                        // 診断本文の長さまたはUTF-8が不正なので、通知全体を拒否する。
                        return false;
                    }

                    if (!ReadQueueStatus(reader, nextState))
                    {
                        return false;
                    }

                    nextState.isConnected = true;
                    break;
                case MESSAGE::READY_RESULT: {
                    std::uint8_t isAccepted = 0;
                    if (!reader.ReadUInt8(isAccepted))
                    {
                        // Readyの受理結果が欠けており、操作完了として扱えない。
                        return false;
                    }

                    if (isAccepted > 1)
                    {
                        // 受理結果は0か1だけなので、未知の値でReadyを確定しない。
                        return false;
                    }

                    if (!ApplyPhase(reader, nextState))
                    {
                        // 状態または戦闘接続先を検証できず、安全に遷移できない。
                        return false;
                    }

                    if (!ReadString(reader, nextState.message, 1024))
                    {
                        // 診断本文の長さまたはUTF-8が不正なので、通知全体を拒否する。
                        return false;
                    }

                    break;
                }
                case MESSAGE::PING: {
                    std::uint32_t sequence = 0;
                    if (requestId)
                    {
                        // サーバーからの自発通知は要求IDが0でなければならない。
                        return false;
                    }

                    if (!reader.ReadUInt32(sequence))
                    {
                        // Pingの照合番号がなく、対応するPongを返せない。
                        return false;
                    }

                    auto pong = MakeMessage(MESSAGE::PONG, 0);
                    pong.WriteUInt32(sequence);
                    if (!enqueue(pong))
                    {
                        // Pongすら送信待ちへ追加できないため、接続を正常とみなさず切断する。
                        return false;
                    }
                    break;
                }
                case MESSAGE::LATENCY:
                    if (requestId)
                    {
                        // サーバーからの自発通知は要求IDが0でなければならない。
                        return false;
                    }

                    if (!reader.ReadUInt32(nextState.rttMilliseconds))
                    {
                        // RTTが欠けた通知で遅延表示を更新しない。
                        return false;
                    }

                    nextState.isLatencyKnown = true;
                    break;
                case MESSAGE::CHAT_MESSAGE: {
                    ChatMessage chat;
                    if (requestId)
                    {
                        // サーバーからの自発通知は要求IDが0でなければならない。
                        return false;
                    }

                    if (!reader.ReadUInt32(chat.unixSeconds))
                    {
                        // 投稿時刻が欠けており、受信履歴を構成できない。
                        return false;
                    }

                    if (!ReadString(reader, chat.name, 80))
                    {
                        // 投稿者名を読み取れないため、履歴へ追加しない。
                        return false;
                    }

                    if (!UserNamePolicy::ValidateAssignedName(chat.name))
                    {
                        // 投稿者名が表示名の契約を満たさないため、履歴へ追加しない。
                        return false;
                    }

                    if (!ReadString(reader, chat.text, CHAT_MAX_BYTES))
                    {
                        // 本文の欠落やサイズ超過があるため、履歴へ追加しない。
                        return false;
                    }

                    if (!IsChatValid(chat.text))
                    {
                        // 空白だけの本文や不正な文字を含む投稿を履歴へ追加しない。
                        return false;
                    }

                    nextState.chatMessages.push_back(std::move(chat));
                    const auto limit = std::clamp<std::size_t>(tcpSettings.chatDisplayLimit, 1, 1000);

                    // 表示履歴を上限内に保ち、最も古い投稿から破棄する。
                    if (nextState.chatMessages.size() > limit)
                    {
                        nextState.chatMessages.erase(nextState.chatMessages.begin());
                    }
                    break;
                }
                case MESSAGE::CHAT_ACK: {
                    std::string messageId;
                    if (!ReadString(reader, messageId, 32))
                    {
                        // 投稿IDを照合できなければ保存完了を確定できない。
                        return false;
                    }
                    if (!pendingCommand)
                    {
                        // 送信待ちがない保存応答は、この接続の要求に対応しない。
                        return false;
                    }
                    if (pendingCommand->command != Command::Chat)
                    {
                        // Readyなどの応答待ちをチャットACKで完了させない。
                        return false;
                    }
                    if (requestId != pendingCommand->id)
                    {
                        // 別要求のACKを受けても、現在の投稿の保存結果は不明。
                        return false;
                    }
                    if (messageId != pendingCommand->chatMessageId)
                    {
                        // IDが異なる保存応答では、保持中の再送情報を破棄しない。
                        return false;
                    }
                    break;
                }
                case MESSAGE::CHAT_REJECTED: {
                    std::string messageId;
                    if (!ReadString(reader, messageId, 32))
                    {
                        // 投稿IDを照合できなければ、どの投稿の拒否か確定できない。
                        return false;
                    }
                    if (!pendingCommand || pendingCommand->command != Command::Chat ||
                        requestId != pendingCommand->id || messageId != pendingCommand->chatMessageId)
                    {
                        // 応答待ちの投稿と一致しない拒否では、再送情報を破棄しない。
                        return false;
                    }
                    if (!ReadString(reader, nextState.message, 1024))
                    {
                        // 拒否理由の長さまたはUTF-8が不正なので、通知全体を拒否する。
                        return false;
                    }
                    nextState.rejectedChatText = pendingCommand->payload;
                    ++nextState.chatRejectionCount;
                    break;
                }
                case MESSAGE::MATCH_FOUND:
                    if (requestId)
                    {
                        // サーバーからの自発通知は要求IDが0でなければならない。
                        return false;
                    }

                    if (!ApplyPhase(reader, nextState))
                    {
                        // 状態または戦闘接続先を検証できず、安全に遷移できない。
                        return false;
                    }

                    if (nextState.phase != Phase::Assigned)
                    {
                        // 割り当て状態でない通知では、戦闘接続を開始できない。
                        return false;
                    }
                    break;
                case MESSAGE::ERROR_MESSAGE:
                    if (!ReadString(reader, nextState.message, 1024))
                    {
                        // 診断本文の長さまたはUTF-8が不正なので、通知全体を拒否する。
                        return false;
                    }
                    break;
                default:
                    // 未知の種別の本文構造は解釈できないため、推測で読み進めない。
                    return false;
                }
                if (reader.GetRemainingSize() != 0)
                {
                    // 既知の本文を読んだ後の余剰データは、バージョン不一致や不正入力の兆候。
                    return false;
                }

                // 要求IDゼロの人数通知などでは、進行中の操作を完了させない。
                if (requestId)
                {
                    if (pendingCommand)
                    {
                        if (requestId == pendingCommand->id)
                        {
                            if (type != MESSAGE::ERROR_MESSAGE)
                            {
                                auto expected = MESSAGE::SNAPSHOT;
                                if (pendingCommand->command == Command::Ready)
                                {
                                    expected = MESSAGE::READY_RESULT;
                                }
                                else if (pendingCommand->command == Command::Cancel)
                                {
                                    expected = MESSAGE::READY_RESULT;
                                }
                                else if (pendingCommand->command == Command::Chat)
                                {
                                    expected = MESSAGE::CHAT_ACK;
                                    if (type == MESSAGE::CHAT_REJECTED)
                                    {
                                        // 拒否も投稿IDを照合済みの正規の応答として完了させる。
                                        expected = MESSAGE::CHAT_REJECTED;
                                    }
                                }
                                else if(pendingCommand->command==Command::MapManifest) { expected=type==MESSAGE::MAP_ERROR?MESSAGE::MAP_ERROR:MESSAGE::MAP_MANIFEST; }
                                else if(pendingCommand->command==Command::MapChunk) { expected=type==MESSAGE::MAP_ERROR?MESSAGE::MAP_ERROR:MESSAGE::MAP_CHUNK; }
                                else if (pendingCommand->command == Command::ReplayManifest)
                                {
                                    expected = type == MESSAGE::REPLAY_ERROR ? MESSAGE::REPLAY_ERROR : MESSAGE::REPLAY_MANIFEST;
                                }
                                else if (pendingCommand->command == Command::ReplayChunk)
                                {
                                    expected = type == MESSAGE::REPLAY_ERROR ? MESSAGE::REPLAY_ERROR : MESSAGE::REPLAY_CHUNK;
                                }
                                if (type != expected)
                                {
                                    // 要求IDが一致しても応答種別が違えば、その操作の完了ではない。
                                    return false;
                                }
                            }
                            m_completedCommand = (std::max)(m_completedCommand, static_cast<std::uint64_t>(requestId));

                            if (pendingCommand->command == Command::Chat)
                            {
                                if (type == MESSAGE::CHAT_ACK || type == MESSAGE::CHAT_REJECTED)
                                {
                                    // 保存済み、または未保存と確定した場合だけ、同じ投稿の再送情報を捨てる。
                                    finishChat();
                                }
                                else if (isChatRetryPending)
                                {
                                    // 再接続後の再送も失敗したら諦める。再接続のたびに切断され続けるのを防ぐ。
                                    nextState.rejectedChatText = pendingCommand->payload;
                                    ++nextState.chatRejectionCount;
                                    finishChat();
                                }
                                else
                                {
                                    // I/O失敗は保存済みか不明な場合もあるため、IDを保持して再接続へ進む。
                                    isChatSaveFailed = true;
                                }
                            }

                            // 実UDP成功の報告が受理されたので、TCPだけを終了できる状態にする。
                            if (pendingCommand->command == Command::BattleSucceeded)
                            {
                                if (type == MESSAGE::SNAPSHOT)
                                {
                                    isTransferred = true;
                                    nextState.isBattleTransferred = true;
                                    nextState.isConnected = false;
                                    nextState.phase = Phase::Playing;
                                }
                            }
                            bool isJoinCompleted = false;
                            if (pendingCommand->command == Command::Open)
                            {
                                if (type == MESSAGE::SNAPSHOT)
                                {
                                    // JOINが拒否された場合は未確認チャットを送信しない。
                                    isJoinCompleted = true;
                                }
                            }
                            pendingCommand.reset();
                            if (isJoinCompleted)
                            {
                                if (unconfirmedChat)
                                {
                                    // 同じ名前で再接続したときだけ、同じ投稿IDを使って保存結果を再確認する。
                                    auto retry = MakeMessage(MESSAGE::CHAT_SEND,
                                                             static_cast<std::uint32_t>(unconfirmedChat->id));
                                    WriteString(retry, unconfirmedChat->chatMessageId);
                                    WriteString(retry, unconfirmedChat->payload);
                                    if (!enqueue(retry))
                                    {
                                        // キューに入らなければ再送成功を仮定せず、接続失敗として扱う。
                                        return false;
                                    }
                                    pendingCommand = unconfirmedChat;
                                    commandStarted = Clock::now();
                                    isChatRetryPending = true;
                                }
                            }
                        }
                    }
                }
                lastReceived = Clock::now();
                // 新しい割り当てでは取得状態を作り直す。マップ配信は確立済みTLSまたは指定形式のループバックTCPに限る。
                if(nextState.phase==Phase::Assigned && nextState.matchId!=mapMatch)
                {
                    mapMatch=nextState.matchId;mapManifest={};mapBytes.clear();
                    nextState.isMapReady=false;nextState.isMapDownloadFailed=false;nextState.mapPath.clear();nextState.mapError.clear();nextState.mapReceivedBytes=nextState.mapTotalBytes=0;
                    const bool trusted=isTls || m_url.starts_with("tcp://127.0.0.1:") || m_url.starts_with("tcp://[::1]:");
                    if(trusted) { Submit(Command::MapManifest,mapMatch); }
                    else { nextState.isMapDownloadFailed=true;nextState.mapError="マップ取得には認証済みTLS接続が必要です。"; }
                }
                state = std::move(nextState);
                Publish(state);
                return true;
            });

            // 本文契約が壊れているため、後続データを推測で処理しない。
            if (!isValid)
            {
                fail("Invalid lobby TCP packet.");
                continue;
            }
        }

        if (isChatSaveFailed)
        {
            // 保存エラーを表示し、同じ投稿IDを保持したまま明示的な再接続を待つ。
            fail(state.message);
            continue;
        }
        // 移動完了後はロビーTCPだけを閉じる。ゲーム接続はClientRuntimeが所有する。
        if (isTransferred)
        {
            clearConnection(true);
            continue;
        }
        if (isTls)
        {
            if (secureStream.IsPeerClosed())
            {
                ShutdownTls(secureStream, socket.value, tcpSettings.tlsShutdownTimeoutMilliseconds, isStopped);
                fail("Lobby TLS connection closed by server.");
                continue;
            }
        }
        const auto now = Clock::now();

        // 受理されたか不明なReadyを保持しないよう、再接続でIdleを作り直させる。
        {
            bool isCommandTimedOut = false;
            // 応答を待っている操作にだけ、要求単位の期限を適用する。
            if (pendingCommand)
            {
                if (now - commandStarted >= std::chrono::milliseconds(tcpSettings.commandTimeoutMilliseconds))
                {
                    isCommandTimedOut = true;
                }
            }
            if (isCommandTimedOut)
            {
                if (unconfirmedChat)
                {
                    // 保存結果が不明な投稿は、再接続後に同じIDで確認する。
                    fail("Chat save acknowledgement timed out. Reconnect to confirm the same message.");
                }
                else
                {
                    // Readyの結果が不明な場合は、新しいIdle参加へ戻して操作をやり直す。
                    fail("Lobby command timed out. Reconnect to reset Ready state.");
                }
            }

            // 先頭フレームの送信期限切れ。古い操作が後から届くのを防ぐ。
            else
            {
                bool isSendTimedOut = false;
                // 送るフレームがある時だけ、先頭フレームが停滞しているかを確認する。
                if (!outgoingFrames.empty())
                {
                    if (now - sendStarted >= std::chrono::milliseconds(tcpSettings.commandTimeoutMilliseconds))
                    {
                        isSendTimedOut = true;
                    }
                }
                if (isSendTimedOut)
                {
                    fail("Lobby TCP send timed out.");
                }

                // 検証済みの完全なメッセージが一定時間なく、サーバー応答停止と判断する。
                else if (now - lastReceived >= std::chrono::milliseconds(tcpSettings.receiveTimeoutMilliseconds))
                {
                    fail("Lobby receive timed out.");
                }
            }
        }
    }
}
