// 実Go TLSと接続する専用実行ファイル。証明書と鍵のファイル入出力は行わない。
#include "TlsLobbyStream.h"
#include "LobbyClient.h"
#include "LobbyProtocol.h"

#ifdef HK_LOBBY_TLS_INTEROP_TESTING
#include "TlsInteropTrust.h"
#endif

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

#pragma comment(lib, "ws2_32.lib")

namespace
{
    using Clock = std::chrono::steady_clock;
    int checks = 0;

    void Check(bool _isValid, const char* _description)
    {
        ++checks;
        if (!_isValid)
        {
            // RAIIによるソケット・Schannel・チェーンエンジンの解放を通して試験を終了する。
            throw std::runtime_error(_description);
        }
    }

    template <class Predicate> void Await(Predicate _predicate, const char* _description)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(8);
        while (Clock::now() < deadline)
        {
            if (_predicate())
            {
                Check(true, _description);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Check(false, _description);
    }

    void AwaitCommand(LobbyClient& _client, std::uint64_t _command, const char* _description)
    {
        Await(
            [&] {
                const auto state = _client.Snapshot();
                if (state.phase == LobbyClient::Phase::Failed)
                {
                    throw std::runtime_error(state.message);
                }
                return state.completedCommand == _command;
            },
            _description);
    }

    class SocketScope final
    {
    public:
        SocketScope() = default;
        SocketScope(const SocketScope&) = delete;
        SocketScope& operator=(const SocketScope&) = delete;

        ~SocketScope()
        {
            Reset();
        }

        void Reset(SOCKET _value = INVALID_SOCKET)
        {
            if (value != INVALID_SOCKET)
            {
                closesocket(value);
            }
            value = _value;
        }

        operator SOCKET() const
        {
            return value;
        }

    private:
        SOCKET value = INVALID_SOCKET;
    };

    class FragmentedConnection final
    {
    public:
        explicit FragmentedConnection(const std::string& _address)
        {
            std::string host;
            std::uint16_t port = 0;
            Check(LobbyProtocol::ParseEndpoint("tls://" + _address, host, port), "parse test endpoint");
            Check(host == "127.0.0.1", "test connection cannot target public host");
            socket.Reset(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
            Check(socket != INVALID_SOCKET, "create test socket");
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port = htons(port);
            if (connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
            {
                socket.Reset();
                throw std::runtime_error("loopback TCP connection failed");
            }
            Check(SetSocketNonBlocking(socket), "nonblocking test socket");
            const int enabled = 1;
            setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
            sockaddr_in actual{};
            int actualSize = sizeof(actual);
            Check(getpeername(socket, reinterpret_cast<sockaddr*>(&actual), &actualSize) == 0, "inspect actual peer");
            Check(actual.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "actual peer is loopback");
        }

        bool Handshake(const std::string& _target)
        {
            Check(stream.Start(_target, 5000), "start real Schannel handshake");
            const auto deadline = Clock::now() + std::chrono::seconds(6);
            while (!stream.IsEstablished())
            {
                if (!Pump())
                {
                    // 証明書拒否の理由は呼び出し側で確認し、JOINへ進まない。
                    return false;
                }
                Check(Clock::now() < deadline, "real handshake has bounded wait");
            }
            return true;
        }

        void SendPlaintext(std::span<const std::uint8_t> _bytes)
        {
            std::size_t offset = 0;
            const auto deadline = Clock::now() + std::chrono::seconds(6);
            while (offset < _bytes.size())
            {
                Check(Pump(), "pump before application write");
                if (stream.PendingOutput().empty())
                {
                    offset += stream.QueuePlaintext(_bytes.subspan(offset));
                }
                Check(!stream.HasFailed(), "encrypt real application data");
                Check(Clock::now() < deadline, "application enqueue deadline");
            }
            while (!stream.PendingOutput().empty())
            {
                Check(Pump(), "flush fragmented encrypted record");
                Check(Clock::now() < deadline, "encrypted send deadline");
            }
        }

        void Until(LobbyProtocol::MESSAGE _type, std::uint32_t _request)
        {
            const auto deadline = Clock::now() + std::chrono::seconds(6);
            for (;;)
            {
                auto found = std::find_if(frames.begin(), frames.end(), [&](const auto& _frame) {
                    if (_frame.size() < 5)
                    {
                        return false;
                    }
                    if (_frame[0] != static_cast<std::uint8_t>(_type))
                    {
                        return false;
                    }
                    ByteReader reader(_frame);
                    std::uint8_t type = 0;
                    std::uint32_t request = 0;
                    reader.ReadUInt8(type);
                    reader.ReadUInt32(request);
                    return request == _request;
                });
                if (found != frames.end())
                {
                    frames.erase(found);
                    return;
                }
                Check(Pump(), "receive actual TLS lobby frame");
                Check(Clock::now() < deadline, "lobby response deadline");
            }
        }

        void Shutdown()
        {
            Check(stream.BeginShutdown(), "generate native close_notify");
            const auto deadline = Clock::now() + std::chrono::seconds(2);
            while (!stream.PendingOutput().empty())
            {
                Check(Pump(), "send native close_notify");
                Check(Clock::now() < deadline, "shutdown send deadline");
            }
        }

        TlsLobbyStream stream;

    private:
        bool Pump()
        {
            if (!stream.CheckProgress(false))
            {
                return false;
            }
            fd_set readable;
            fd_set writable;
            FD_ZERO(&readable);
            FD_ZERO(&writable);
            FD_SET(socket, &readable);
            if (!stream.PendingOutput().empty())
            {
                FD_SET(socket, &writable);
            }
            timeval delay{0, 1000};
            Check(select(0, &readable, &writable, nullptr, &delay) >= 0, "select native TLS socket");
            if (FD_ISSET(socket, &writable))
            {
                const auto output = stream.PendingOutput();
                // 実暗号文を5 bytesずつ送信し、送信途中の同じレコードを維持する。
                const auto byteCount = std::min<std::size_t>(5, output.size());
                const int sent =
                    send(socket, reinterpret_cast<const char*>(output.data()), static_cast<int>(byteCount), 0);
                if (sent > 0)
                {
                    if (!stream.ConsumeOutput(static_cast<std::size_t>(sent)))
                    {
                        return false;
                    }
                }
                else if (GetSocketError() != WSAEWOULDBLOCK)
                {
                    stream.FailSocket(GetSocketError());
                    return false;
                }
            }
            if (FD_ISSET(socket, &readable))
            {
                // 実暗号文を7 bytesずつ渡し、Schannelの不足データ経路を通す。
                std::uint8_t bytes[7];
                const int received = recv(socket, reinterpret_cast<char*>(bytes), sizeof(bytes), 0);
                if (received == 0)
                {
                    stream.NotifyEof();
                    return false;
                }
                if (received < 0)
                {
                    if (GetSocketError() != WSAEWOULDBLOCK)
                    {
                        stream.FailSocket(GetSocketError());
                        return false;
                    }
                }
                else if (!stream.FeedCiphertext({bytes, static_cast<std::size_t>(received)}))
                {
                    return false;
                }
            }
            const auto plaintext = stream.TakePlaintext();
            Check(decoder.Feed(plaintext,
                               [&](auto _frame) {
                                   frames.emplace_back(_frame.begin(), _frame.end());
                                   return true;
                               }),
                  "decode actual fragmented TLS application stream");
            return true;
        }

        SocketScope socket;
        LobbyProtocol::FrameDecoder decoder;
        std::vector<std::vector<std::uint8_t>> frames;
    };

    void TestNormalLobby(const std::string& _address)
    {
        const auto url = "tls://" + _address;
        {
            LobbyClient first(url);
            LobbyClient second(url);
            AwaitCommand(first, first.Submit(LobbyClient::Command::Open, "Alice"), "first TLS JOIN");
            AwaitCommand(second, second.Submit(LobbyClient::Command::Open, "Bob"), "second TLS JOIN");
            Await([&] { return first.Snapshot().participantCount == 2; }, "server authority participants");
            const auto firstId = first.Snapshot().playerId;
            Check(!firstId.empty(), "server assigned first player ID");

            AwaitCommand(first, first.Submit(LobbyClient::Command::Ready), "register first Ready");
            Await([&] { return second.Snapshot().readyCount == 1; }, "Ready broadcast to other client");
            AwaitCommand(first, first.Submit(LobbyClient::Command::Cancel), "cancel first Ready");
            AwaitCommand(second, second.Submit(LobbyClient::Command::Ready), "register second Ready");
            AwaitCommand(second, second.Submit(LobbyClient::Command::Cancel), "cancel second Ready");
            Check(first.Snapshot().phase == LobbyClient::Phase::Idle, "no match with one Ready");

            AwaitCommand(first, first.Submit(LobbyClient::Command::Chat, "Schannel A to B"), "first durable chat ACK");
            AwaitCommand(second, second.Submit(LobbyClient::Command::Chat, "Schannel B to A"),
                         "second durable chat ACK");
            Await([&] { return first.Snapshot().chatMessages.size() == 2; }, "first received both messages");
            Await([&] { return second.Snapshot().chatMessages.size() == 2; }, "second received both messages");
            Check(first.Snapshot().chatMessages[0].text == "Schannel A to B", "first message unchanged");
            Check(first.Snapshot().chatMessages[1].text == "Schannel B to A", "second message unchanged");

            AwaitCommand(first, first.Submit(LobbyClient::Command::Leave), "TLS leave");
            Await([&] { return second.Snapshot().participantCount == 1; }, "server removed disconnected peer");
            AwaitCommand(first, first.Submit(LobbyClient::Command::Open, "Alice"), "TLS reconnect JOIN");
            Check(first.Snapshot().playerId != firstId, "reconnect gets fresh server player ID");
            Check(first.Snapshot().chatMessages.empty(), "reconnect does not replay chat history");
            AwaitCommand(first, first.Submit(LobbyClient::Command::Chat, "Schannel after reconnect"),
                         "chat works after reconnect");
            Await([&] { return second.Snapshot().chatMessages.size() == 3; }, "reconnect chat delivered to second");
            AwaitCommand(first, first.Submit(LobbyClient::Command::Leave), "leave first client");
            AwaitCommand(second, second.Submit(LobbyClient::Command::Leave), "leave second client");
        }
        {
            FragmentedConnection connection(_address);
            Check(connection.Handshake("localhost"), "native DNS target validation over loopback");
            using namespace LobbyProtocol;
            auto join = MakeMessage(MESSAGE::JOIN, 1);
            WriteString(join, "Fragmented");
            auto cancel = MakeMessage(MESSAGE::SET_READY, 2);
            cancel.WriteUInt8(0);
            auto combined = Frame(join);
            const auto cancelFrame = Frame(cancel);
            combined.insert(combined.end(), cancelFrame.begin(), cancelFrame.end());
            connection.SendPlaintext(combined);
            connection.Until(MESSAGE::SNAPSHOT, 1);
            connection.Until(MESSAGE::READY_RESULT, 2);
            auto ready = MakeMessage(MESSAGE::SET_READY, 3);
            ready.WriteUInt8(1);
            const auto splitFrame = Frame(ready);
            connection.SendPlaintext(std::span<const std::uint8_t>(splitFrame).first(2));
            connection.SendPlaintext(std::span<const std::uint8_t>(splitFrame).subspan(2));
            connection.Until(MESSAGE::READY_RESULT, 3);
            auto finalCancel = MakeMessage(MESSAGE::SET_READY, 4);
            finalCancel.WriteUInt8(0);
            connection.SendPlaintext(Frame(finalCancel));
            connection.Until(MESSAGE::READY_RESULT, 4);
            connection.Shutdown();
            std::cout
                << "FRAMING combined_frames=2 split_frame_records=2 encrypted_send_chunk=5 encrypted_receive_chunk=7\n";
        }
    }

    void TestRejectedLobby(const std::string& _address, const std::string& _scenario)
    {
        if (_scenario == "wrong-name-dns")
        {
            FragmentedConnection connection(_address);
            Check(!connection.Handshake("wrong.invalid"), "native DNS name mismatch rejected");
            Check(connection.stream.GetError().reason == TlsLobbyStream::FAILURE::CERTIFICATE,
                  "DNS failure classified");
            const std::uint8_t application[] = {1, 2, 3};
            Check(connection.stream.QueuePlaintext(application) == 0,
                  "application data blocked after certificate rejection");
            std::cout << "REJECT " << connection.stream.GetError().Describe() << '\n';
            return;
        }
        LobbyClient client("tls://" + _address);
        client.Submit(LobbyClient::Command::Open, "MustNotJoin");
        Await([&] { return client.Snapshot().phase == LobbyClient::Phase::Failed; },
              "real certificate rejection reaches lobby worker");
        const auto state = client.Snapshot();
        Check(!state.isConnected, "rejected peer is never connected");
        Check(state.playerId.empty(), "rejected peer has no lobby player ID");
        Check(!UserIdUtility::IsValid(state.joinIdentity), "rejected peer has no game authentication identity");
        Check(state.message.find("certificate validation failed") != std::string::npos,
              "concrete certificate failure propagated");
        std::cout << "REJECT " << state.message << '\n';
    }
} // namespace

int main()
{
    try
    {
        std::string address;
        std::string publicRoot;
        std::string scenario;
        std::getline(std::cin, address);
        std::getline(std::cin, publicRoot);
        std::getline(std::cin, scenario);
        Check(address.starts_with("127.0.0.1:"), "fixture is literal loopback");
        WSADATA winsock{};
        Check(WSAStartup(MAKEWORD(2, 2), &winsock) == 0, "Winsock startup");

        struct WinsockScope
        {
            ~WinsockScope()
            {
                WSACleanup();
            }
        } winsockScope;

#ifdef HK_LOBBY_TLS_INTEROP_TESTING
        TlsInteropTrust trust;
        Check(trust.Initialize(publicRoot), "create exclusive memory-only trust engine");
        std::cout << "TRUST dedicated-memory-engine no-ignore-flags no-os-store-writes\n";
#else
        Check(scenario == "default-untrusted", "default trust executable only tests rejection of ephemeral CA");
        std::cout << "TRUST production-schannel-auto-validation\n";
#endif
        if (scenario == "valid")
        {
            TestNormalLobby(address);
        }
        else
        {
            TestRejectedLobby(address, scenario);
        }
#ifdef HK_LOBBY_TLS_INTEROP_TESTING
        std::cout << "POST_HANDSHAKE count=" << TlsLobbyStream::GetInteropPostHandshakeCountForTests() << '\n';
#endif
        std::cout << "PASS " << checks << " real Go/Schannel interop checks\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
