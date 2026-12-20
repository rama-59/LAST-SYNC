// SSPI置換試験は制御フローと所有権の試験。暗号化や証明書検証の成功証明には使用しない。
#include "LobbyClient.h"
#include "LobbyProtocol.h"
#include "TlsLobbyStream.h"

// SCH_CREDENTIALSにはUNICODE_STRINGが必要なため、SDKヘッダーの順序を固定する。
// clang-format off
#define SCHANNEL_USE_BLACKLISTS
#include <winternl.h>
#include <schannel.h>
// clang-format on

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace
{
    int checks = 0;

    void Check(bool _isValid, const char* _description)
    {
        ++checks;
        if (!_isValid)
        {
            // 最初の不一致で終了し、その後の試験を成功として数えない。
            std::cerr << "FAIL " << checks << ": " << _description << '\n';
            std::exit(1);
        }
    }

    struct FakeSecurity
    {
        inline static FakeSecurity* active = nullptr;
        SecurityFunctionTableW functions{};
        int acquired = 0;
        int freed = 0;
        int deleted = 0;
        int allocated = 0;
        int released = 0;
        int initialized = 0;
        int encrypted = 0;
        int decrypted = 0;
        bool isShutdown = false;
        SECURITY_STATUS credentialFailure = SEC_E_OK;
        SECURITY_STATUS handshakeFailure = SEC_E_OK;
        bool isConfidential = true;
        bool isQueryFailure = false;
        bool isEmptyPostHandshakePending = false;

        FakeSecurity()
        {
            active = this;
            functions.AcquireCredentialsHandleW = Acquire;
            functions.FreeCredentialsHandle = Free;
            functions.InitializeSecurityContextW = Initialize;
            functions.DeleteSecurityContext = Delete;
            functions.FreeContextBuffer = Release;
            functions.QueryContextAttributesW = Query;
            functions.EncryptMessage = Encrypt;
            functions.DecryptMessage = Decrypt;
            functions.ApplyControlToken = Control;
        }

        static SECURITY_STATUS SEC_ENTRY Acquire(SEC_WCHAR*, SEC_WCHAR*, unsigned long _usage, void*, void* _settings,
                                                 SEC_GET_KEY_FN, void*, PCredHandle _credentials, PTimeStamp)
        {
            auto& instance = *active;
            const auto& settings = *static_cast<SCH_CREDENTIALS*>(_settings);
            Check(_usage == SECPKG_CRED_OUTBOUND, "outbound credentials");
            Check((settings.dwFlags & SCH_CRED_AUTO_CRED_VALIDATION) != 0, "automatic certificate validation required");
            Check((settings.dwFlags & SCH_CRED_MANUAL_CRED_VALIDATION) == 0, "manual validation never enabled");
            Check((settings.dwFlags & SCH_CRED_NO_SERVERNAME_CHECK) == 0, "target name validation never disabled");
            Check((settings.dwFlags & SCH_CRED_NO_DEFAULT_CREDS) != 0, "no implicit user certificate");
            Check(settings.cCreds == 0, "no client private key");
            Check(settings.cTlsParameters == 1, "explicit TLS protocol policy");
            Check((settings.pTlsParameters[0].grbitDisabledProtocols & SP_PROT_TLS1_1_CLIENT) != 0, "TLS 1.1 disabled");
            if (instance.credentialFailure != SEC_E_OK)
            {
                return instance.credentialFailure;
            }
            ++instance.acquired;
            *_credentials = {1, 1};
            return SEC_E_OK;
        }

        static void Output(PSecBufferDesc _output, const std::vector<std::uint8_t>& _bytes, int _index = 0)
        {
            auto* allocation = new std::uint8_t[_bytes.size()];
            std::copy(_bytes.begin(), _bytes.end(), allocation);
            _output->pBuffers[_index].pvBuffer = allocation;
            _output->pBuffers[_index].cbBuffer = static_cast<unsigned long>(_bytes.size());
            ++active->allocated;
        }

        static SECURITY_STATUS SEC_ENTRY Initialize(PCredHandle, PCtxtHandle _oldContext, SEC_WCHAR* _target,
                                                    unsigned long _flags, unsigned long, unsigned long,
                                                    PSecBufferDesc _input, unsigned long, PCtxtHandle _newContext,
                                                    PSecBufferDesc _output, unsigned long* _attributes, PTimeStamp)
        {
            auto& instance = *active;
            ++instance.initialized;
            Check(std::wstring(_target) == L"lobby.test", "bare target name passed to Windows");
            Check((_flags & ISC_REQ_MANUAL_CRED_VALIDATION) == 0, "no SSPI validation bypass");
            *_newContext = {2, 2};
            if (instance.isShutdown)
            {
                Output(_output, {0x15, 0, 0xee});
                return SEC_I_CONTEXT_EXPIRED;
            }
            if (_oldContext == nullptr)
            {
                Check(_input == nullptr, "initial context has no peer token");
                Output(_output, {'C', 'H'});
                return SEC_I_CONTINUE_NEEDED;
            }
            if (instance.isEmptyPostHandshakePending)
            {
                // Schannel内部に後続メッセージが取り込まれ、EXTRAが返らない場合を再現する。
                Check(_input->pBuffers[0].BufferType == SECBUFFER_TOKEN, "post-handshake input is a token");
                Check(_input->pBuffers[0].cbBuffer == 0, "no EXTRA uses an empty token");
                *_attributes = ISC_RET_STREAM | ISC_RET_CONFIDENTIALITY;
                instance.isEmptyPostHandshakePending = false;
                return SEC_E_OK;
            }
            if (_input->pBuffers[0].cbBuffer < 3)
            {
                _input->pBuffers[1] = {3 - _input->pBuffers[0].cbBuffer, SECBUFFER_MISSING, nullptr};
                return SEC_E_INCOMPLETE_MESSAGE;
            }
            if (instance.handshakeFailure != SEC_E_OK)
            {
                // エラー時にSSPIが確保したALERTも回収されることを試験する。
                Output(_output, {'A'}, 1);
                return instance.handshakeFailure;
            }
            const auto count = _input->pBuffers[0].cbBuffer;
            _input->pBuffers[1] = {count - 3, SECBUFFER_EXTRA, nullptr};
            *_attributes = ISC_RET_STREAM;
            if (instance.isConfidential)
            {
                *_attributes |= ISC_RET_CONFIDENTIALITY;
            }
            Output(_output, {'F', 'I', 'N'});
            return SEC_E_OK;
        }

        static SECURITY_STATUS SEC_ENTRY Free(PCredHandle)
        {
            ++active->freed;
            return SEC_E_OK;
        }

        static SECURITY_STATUS SEC_ENTRY Delete(PCtxtHandle)
        {
            ++active->deleted;
            return SEC_E_OK;
        }

        static SECURITY_STATUS SEC_ENTRY Release(void* _allocation)
        {
            ++active->released;
            delete[] static_cast<std::uint8_t*>(_allocation);
            return SEC_E_OK;
        }

        static SECURITY_STATUS SEC_ENTRY Query(PCtxtHandle, unsigned long _attribute, void* _result)
        {
            Check(_attribute == SECPKG_ATTR_STREAM_SIZES, "query stream record sizes");
            if (active->isQueryFailure)
            {
                return SEC_E_INTERNAL_ERROR;
            }
            *static_cast<SecPkgContext_StreamSizes*>(_result) = {2, 3, 4, 4, 1};
            return SEC_E_OK;
        }

        static SECURITY_STATUS SEC_ENTRY Control(PCtxtHandle, PSecBufferDesc _control)
        {
            Check(*static_cast<unsigned long*>(_control->pBuffers[0].pvBuffer) == SCHANNEL_SHUTDOWN,
                  "Schannel shutdown control token");
            active->isShutdown = true;
            return SEC_E_OK;
        }

        static SECURITY_STATUS SEC_ENTRY Encrypt(PCtxtHandle, unsigned long, PSecBufferDesc _record, unsigned long)
        {
            ++active->encrypted;
            auto* header = static_cast<std::uint8_t*>(_record->pBuffers[0].pvBuffer);
            header[0] = 0x17;
            header[1] = static_cast<std::uint8_t>(_record->pBuffers[1].cbBuffer);
            *static_cast<std::uint8_t*>(_record->pBuffers[2].pvBuffer) = 0xee;
            // 予約した3 bytesから実際の1 byteへ短縮し、領域の連結方法も検証する。
            _record->pBuffers[2].cbBuffer = 1;
            return SEC_E_OK;
        }

        static SECURITY_STATUS SEC_ENTRY Decrypt(PCtxtHandle, PSecBufferDesc _record, unsigned long, unsigned long*)
        {
            ++active->decrypted;
            auto* bytes = static_cast<std::uint8_t*>(_record->pBuffers[0].pvBuffer);
            const auto size = _record->pBuffers[0].cbBuffer;
            if (size < 2)
            {
                return SEC_E_INCOMPLETE_MESSAGE;
            }
            const auto recordSize = static_cast<unsigned long>(bytes[1] + 3);
            if (size < recordSize)
            {
                _record->pBuffers[1] = {recordSize - size, SECBUFFER_MISSING, nullptr};
                return SEC_E_INCOMPLETE_MESSAGE;
            }
            if (bytes[recordSize - 1] != 0xee)
            {
                return SEC_E_MESSAGE_ALTERED;
            }
            const auto kind = bytes[0];
            _record->pBuffers[0] = {2, SECBUFFER_STREAM_HEADER, bytes};
            _record->pBuffers[1] = {static_cast<unsigned long>(bytes[1]), SECBUFFER_DATA, bytes + 2};
            _record->pBuffers[2] = {1, SECBUFFER_STREAM_TRAILER, bytes + recordSize - 1};
            _record->pBuffers[3] = {size - recordSize, SECBUFFER_EXTRA, bytes + recordSize};
            if (kind == 0x15)
            {
                return SEC_I_CONTEXT_EXPIRED;
            }
            if (kind == 0x16)
            {
                if (size == recordSize)
                {
                    active->isEmptyPostHandshakePending = true;
                    _record->pBuffers[3] = {0, SECBUFFER_EMPTY, nullptr};
                }
                return SEC_I_RENEGOTIATE;
            }
            return SEC_E_OK;
        }

        void CheckReleased() const
        {
            Check(acquired == freed, "credentials released exactly once");
            Check(acquired == deleted, "context released exactly once");
            Check(allocated == released, "all SSPI outputs freed exactly once");
        }
    };

    std::vector<std::uint8_t> Record(std::span<const std::uint8_t> _plaintext, std::uint8_t _kind = 0x17)
    {
        // これはAPI置換用のマーカーであり、暗号方式・実TLSレコードではない。
        std::vector<std::uint8_t> result{_kind, static_cast<std::uint8_t>(_plaintext.size())};
        result.insert(result.end(), _plaintext.begin(), _plaintext.end());
        result.push_back(0xee);
        return result;
    }

    void EstablishFake(TlsLobbyStream& _stream)
    {
        Check(_stream.Start("lobby.test", 1000), "start fake handshake");
        Check(_stream.ConsumeOutput(_stream.PendingOutput().size()), "send client hello");
        const std::uint8_t reply[] = {'S', 'H', '!'};
        Check(_stream.FeedCiphertext(reply), "feed fake server hello");
        Check(!_stream.IsEstablished(), "final handshake output must be sent");
        Check(_stream.ConsumeOutput(_stream.PendingOutput().size()), "send final handshake token");
        Check(_stream.IsEstablished(), "fake handshake completed");
    }

    void TestRecordsAndOwnership()
    {
        FakeSecurity security;
        {
            TlsLobbyStream stream(security.functions);
            Check(stream.Start("lobby.test", 1000), "start fragmented handshake");
            const std::uint8_t application[] = {1, 2, 3};
            Check(stream.QueuePlaintext(application) == 0, "no application data before handshake");
            Check(stream.ConsumeOutput(1), "partial client hello send");
            Check(stream.PendingOutput().size() == 1, "unsent client hello preserved");
            Check(stream.ConsumeOutput(1), "finish client hello");
            const std::uint8_t first[] = {'S'};
            Check(stream.FeedCiphertext(first), "partial server hello");
            Check(!stream.IsEstablished(), "partial hello not accepted");
            const std::uint8_t rest[] = {'H', '!'};
            Check(stream.FeedCiphertext(rest), "complete server hello");

            auto body = LobbyProtocol::MakeMessage(LobbyProtocol::MESSAGE::JOIN, 7);
            LobbyProtocol::WriteString(body, "test");
            const auto frame = LobbyProtocol::Frame(body);
            auto records = Record(std::span<const std::uint8_t>(frame).first(3));
            const auto tail = Record(std::span<const std::uint8_t>(frame).subspan(3));
            records.insert(records.end(), tail.begin(), tail.end());
            Check(stream.FeedCiphertext(std::span<const std::uint8_t>(records).first(1)),
                  "data arriving with final handshake output pending");
            Check(!stream.HasPlaintext(), "data held until final token sent");
            while (!stream.PendingOutput().empty())
            {
                Check(stream.ConsumeOutput(1), "fragment final handshake send");
            }
            Check(stream.IsEstablished(), "ready after final token sent");
            Check(stream.FeedCiphertext(std::span<const std::uint8_t>(records).subspan(1)),
                  "combined record and split frame");
            Check(stream.TakePlaintext() == frame, "TLS record boundary removed independently of frame boundary");

            std::vector<std::uint8_t> wire;
            std::size_t plainOffset = 0;
            while (plainOffset < frame.size())
            {
                const auto accepted = stream.QueuePlaintext(std::span<const std::uint8_t>(frame).subspan(plainOffset));
                Check(accepted > 0, "large frame split into maximum-message records");
                plainOffset += accepted;
                const int encryptedBeforePartialSend = security.encrypted;
                Check(stream.QueuePlaintext(application) == 0, "partial output prevents reencryption");
                Check(security.encrypted == encryptedBeforePartialSend, "no duplicate encryption call");
                while (!stream.PendingOutput().empty())
                {
                    wire.push_back(stream.PendingOutput().front());
                    Check(stream.ConsumeOutput(1), "one-byte encrypted sends");
                }
            }
            for (const auto byte : wire)
            {
                Check(stream.FeedCiphertext({&byte, 1}), "one-byte encrypted receives");
            }
            LobbyProtocol::FrameDecoder decoder;
            int frames = 0;
            Check(decoder.Feed(stream.TakePlaintext(),
                               [&](auto _body) {
                                   ++frames;
                                   return std::equal(_body.begin(), _body.end(), frame.begin() + 4);
                               }),
                  "decrypted split frame parsed by existing decoder");
            Check(frames == 1, "one lobby frame regardless of TLS record count");

            Check(stream.BeginShutdown(), "create close_notify");
            Check(stream.BeginShutdown(), "shutdown request idempotent");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "flush close_notify");
            stream.Reset();
            stream.Reset();
        }
        security.CheckReleased();
    }

    void TestErrorsAndPeerShutdown()
    {
        for (const auto status : {SEC_E_UNTRUSTED_ROOT, SEC_E_CERT_EXPIRED, SEC_E_WRONG_PRINCIPAL, SEC_E_INVALID_TOKEN})
        {
            FakeSecurity security;
            security.handshakeFailure = status;
            TlsLobbyStream stream(security.functions);
            Check(stream.Start("lobby.test", 1000), "start failing handshake");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "send hello before failure");
            const std::uint8_t reply[] = {'B', 'A', 'D'};
            Check(!stream.FeedCiphertext(reply), "SSPI failure propagated");
            Check(stream.GetError().nativeStatus == status, "concrete SSPI error preserved");
            Check(!stream.GetError().Describe().empty(), "error available to caller");
            Check(!stream.IsEstablished(), "failure never publishes ready state");
            stream.Reset();
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            EstablishFake(stream);
            const auto closed = Record({}, 0x15);
            Check(stream.FeedCiphertext(closed), "receive authenticated close_notify");
            Check(stream.IsPeerClosed(), "authenticated peer close recognized");
            Check(stream.QueuePlaintext(closed) == 0, "no send after peer close");
            stream.NotifyEof();
            Check(!stream.HasFailed(), "EOF after close_notify is normal");
            Check(stream.BeginShutdown(), "reply close_notify");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "send close reply");
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            Check(stream.Start("lobby.test", 1000), "start immediate peer-close test");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "send hello before immediate close");
            std::vector<std::uint8_t> combined{'S', 'H', '!'};
            const auto closeRecord = Record({}, 0x15);
            combined.insert(combined.end(), closeRecord.begin(), closeRecord.end());
            Check(stream.FeedCiphertext(combined), "handshake reply coalesced with close_notify");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "drain final authentication token");
            Check(stream.IsPeerClosed(), "coalesced close recognized without TCP EOF");
            Check(!stream.IsEstablished(), "coalesced close does not authorize JOIN");
            Check(!stream.CheckProgress(false), "closed peer terminates handshake wait");
            Check(stream.GetError().reason == TlsLobbyStream::FAILURE::PEER_CLOSED,
                  "authenticated close has concrete reason");
            Check(stream.BeginShutdown(), "reply to close received during handshake completion");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "drain reciprocal close_notify");
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            EstablishFake(stream);
            auto update = Record({}, 0x16);
            update.insert(update.end(), {'S', 'H', '!'});
            Check(stream.FeedCiphertext(update), "post-handshake token returned to SSPI");
            Check(!stream.IsEstablished(), "post-handshake output gates application send");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "send post-handshake token");
            Check(stream.IsEstablished(), "post-handshake completed");
            stream.NotifyEof();
            Check(stream.GetError().reason == TlsLobbyStream::FAILURE::TRUNCATED, "EOF without close_notify rejected");
            security.CheckReleased();
        }
        for (const bool isCanceled : {false, true})
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            Check(stream.Start("lobby.test", 1), "start cancellation/timeout test");
            if (!isCanceled)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            Check(!stream.CheckProgress(isCanceled), "pending handshake aborted");
            auto expectedFailure = TlsLobbyStream::FAILURE::TIMEOUT;
            if (isCanceled)
            {
                expectedFailure = TlsLobbyStream::FAILURE::CANCELED;
            }
            Check(stream.GetError().reason == expectedFailure,
                  "timeout and cancellation distinguished");
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            Check(stream.Start("lobby.test", 20), "start final-token deadline test");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "send hello before deadline");
            const std::uint8_t reply[] = {'S', 'H', '!'};
            Check(stream.FeedCiphertext(reply), "certificate validated before deadline");
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            Check(!stream.ConsumeOutput(stream.PendingOutput().size()),
                  "final token cannot publish ready after deadline");
            Check(stream.GetError().reason == TlsLobbyStream::FAILURE::TIMEOUT, "final-token deadline reported");
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            EstablishFake(stream);
            const std::uint8_t application[] = {7, 8, 9};
            Check(stream.FeedCiphertext(Record(application, 0x16)), "post-handshake without EXTRA");
            Check(stream.IsEstablished(), "empty-token continuation completes");
            Check(stream.TakePlaintext() == std::vector<std::uint8_t>({7, 8, 9}),
                  "DATA accompanying renegotiation remains application data");
            stream.Reset();
            security.CheckReleased();
        }
        for (const bool isQueryFailure : {false, true})
        {
            FakeSecurity security;
            security.isQueryFailure = isQueryFailure;
            security.isConfidential = isQueryFailure;
            TlsLobbyStream stream(security.functions);
            Check(stream.Start("lobby.test", 1000), "start invalid-negotiation test");
            Check(stream.ConsumeOutput(stream.PendingOutput().size()), "send hello for invalid negotiation");
            const std::uint8_t reply[] = {'S', 'H', '!'};
            Check(!stream.FeedCiphertext(reply), "missing confidentiality or stream sizes rejected");
            Check(stream.GetError().reason == TlsLobbyStream::FAILURE::HANDSHAKE, "invalid negotiation reported");
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            security.credentialFailure = SEC_E_INSUFFICIENT_MEMORY;
            TlsLobbyStream stream(security.functions);
            Check(!stream.Start("lobby.test", 1000), "credential acquisition failure propagated");
            Check(stream.GetError().reason == TlsLobbyStream::FAILURE::CREDENTIALS, "credential error distinguished");
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            EstablishFake(stream);
            const std::vector<std::uint8_t> oversized(256 * 1024 + 1);
            Check(!stream.FeedCiphertext(oversized), "receive allocation bound enforced");
            security.CheckReleased();
        }
        {
            FakeSecurity security;
            TlsLobbyStream stream(security.functions);
            EstablishFake(stream);
            auto altered = Record({});
            altered.back() = 0;
            Check(!stream.FeedCiphertext(altered), "record verification failure propagated");
            security.CheckReleased();
        }
    }

    // 実Schannelを使用する拒否系。証明書・秘密鍵は生成しない。
    class LoopbackPeer final
    {
    public:
        explicit LoopbackPeer(bool _isPlaintextReply) : isPlaintextReply(_isPlaintextReply)
        {
            listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            Check(listener != INVALID_SOCKET, "create loopback listener");
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Check(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "bind literal loopback");
            int size = sizeof(address);
            Check(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0, "read real bound socket");
            Check(address.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "actual socket is 127.0.0.1");
            port = ntohs(address.sin_port);
            Check(listen(listener, 1) == 0, "listen only on loopback");
            std::cout << "LOOPBACK " << "127.0.0.1:" << port << '\n';
            worker = std::thread([this] { Run(); });
        }

        ~LoopbackPeer()
        {
            isStopped = true;
            worker.join();
            closesocket(listener);
        }

        std::uint16_t port = 0;
        std::atomic<bool> isHelloReceived = false;
        std::atomic<bool> isTlsHello = false;

    private:
        void Run()
        {
            SOCKET connection = INVALID_SOCKET;
            while (!isStopped)
            {
                fd_set readable;
                FD_ZERO(&readable);
                SOCKET readSocket = connection;
                if (connection == INVALID_SOCKET)
                {
                    readSocket = listener;
                }
                FD_SET(readSocket, &readable);
                timeval delay{0, 10000};
                if (select(0, &readable, nullptr, nullptr, &delay) != 1)
                {
                    continue;
                }
                if (connection == INVALID_SOCKET)
                {
                    connection = accept(listener, nullptr, nullptr);
                    continue;
                }
                std::uint8_t bytes[16384];
                const int count = recv(connection, reinterpret_cast<char*>(bytes), sizeof(bytes), 0);
                if (count <= 0)
                {
                    break;
                }
                if (!isHelloReceived)
                {
                    isTlsHello = bytes[0] == 0x16;
                    isHelloReceived = true;
                }
                if (isPlaintextReply)
                {
                    const char plaintext[] = "not a TLS server";
                    send(connection, plaintext, sizeof(plaintext), 0);
                    break;
                }
            }
            if (connection != INVALID_SOCKET)
            {
                closesocket(connection);
            }
        }

        SOCKET listener = INVALID_SOCKET;
        bool isPlaintextReply = false;
        std::atomic<bool> isStopped = false;
        std::thread worker;
    };

    template <class Predicate> void Await(Predicate _predicate, const char* _description)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline)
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

    void TestRealSchannelWorker()
    {
        for (const bool isPlaintextReply : {false, true})
        {
            LoopbackPeer peer(isPlaintextReply);
            LobbyClient::TcpSettings settings;
            settings.tlsHandshakeTimeoutMilliseconds = 150;
            // 解決不能な認証名でも、LAN指定したソケットへTLSが送られることを確認します。
            settings.lanHost = "127.0.0.1";
            LobbyClient client("tls://lan-route.invalid:" + std::to_string(peer.port), settings);
            client.Submit(LobbyClient::Command::Open, "TLS test");
            Await([&] { return client.Snapshot().phase == LobbyClient::Phase::Failed; },
                  "real Schannel rejection returned to worker");
            Check(peer.isHelloReceived, "real ClientHello observed");
            Check(peer.isTlsHello, "TLS handshake sent before lobby JOIN");
            Check(!client.Snapshot().isConnected, "failed TLS never joined lobby");
            if (!isPlaintextReply)
            {
                Check(client.Snapshot().message.find("timed out") != std::string::npos,
                      "handshake has separate timeout");
            }
        }
        {
            LoopbackPeer peer(false);
            LobbyClient::TcpSettings settings;
            settings.tlsHandshakeTimeoutMilliseconds = 30000;
            LobbyClient client("tls://127.0.0.1:" + std::to_string(peer.port), settings);
            client.Submit(LobbyClient::Command::Open, "cancel");
            Await([&] { return peer.isHelloReceived.load(); }, "handshake in progress before cancellation");
            const auto started = std::chrono::steady_clock::now();
            client.Submit(LobbyClient::Command::Leave);
            Await([&] { return client.Snapshot().phase == LobbyClient::Phase::Closed; },
                  "Leave cancels pending TLS handshake");
            Check(std::chrono::steady_clock::now() - started < std::chrono::seconds(1),
                  "cancellation does not wait for handshake timeout");
        }
    }
} // namespace

int main()
{
    for (const auto* host : {"192.168.0.14", "10.1.2.3", "172.16.0.1", "172.31.255.254", "127.0.0.1"})
    {
        Check(LobbyClient::IsAllowedLanHost(host), "private IPv4 route accepted");
    }
    for (const auto* host : {"", "203.0.113.22", "172.15.0.1", "172.32.0.1", "192.168.0.256", "192.168.0",
                            "192.168.0.14.1", "192.168.00.14", "192.168.0.14:8081", "localhost", "::1"})
    {
        Check(!LobbyClient::IsAllowedLanHost(host), "invalid or non-private IPv4 route rejected");
    }
    Check(LobbyClient::IsAllowedUrl("tls://lobby.test:8081"), "TLS endpoint allowed");
    Check(LobbyClient::IsAllowedUrl("tls://127.0.0.1:8081"), "TLS IPv4 endpoint allowed");
    Check(LobbyClient::IsAllowedUrl("tls://[::1]:8081"), "TLS IPv6 endpoint allowed");
    Check(!LobbyClient::IsAllowedUrl("tls://lobby.test:0"), "TLS port zero rejected");
    Check(!LobbyClient::IsAllowedUrl("tls://lobby.test:8081/path"), "TLS URL path rejected");

    WSADATA winsock{};
    Check(WSAStartup(MAKEWORD(2, 2), &winsock) == 0, "Winsock startup");
    TestRecordsAndOwnership();
    TestErrorsAndPeerShutdown();
    TestRealSchannelWorker();
    WSACleanup();
    std::cout << "PASS " << checks << " TLS stream checks (SSPI mock and real loopback rejection paths)\n";
}
