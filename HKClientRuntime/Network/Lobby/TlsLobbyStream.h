#pragma once

#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif

#include "12-Network/SocketPlatform.h"
#include <security.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(HK_LOBBY_TLS_INTEROP_TESTING)
#if !defined(HK_LOBBY_TEST_EXECUTABLE)
#error TLS interop trust is restricted to the dedicated test executable.
#endif
#endif

// TLS (Transport Layer Security) のレコード処理だけを担当する。
// 所有者は通信ワーカー一つに限定する。ソケット・ロビーフレーム・UIは所有しない。
class TlsLobbyStream final
{
public:
    enum class FAILURE
    {
        NONE,
        CONFIGURATION,
        CREDENTIALS,
        CERTIFICATE,
        HANDSHAKE,
        RECORD,
        PEER_CLOSED,
        TRUNCATED,
        TIMEOUT,
        CANCELED,
        SOCKET_IO
    };

    struct Error
    {
        FAILURE reason = FAILURE::NONE;
        long nativeStatus = 0;

        std::string Describe() const;
    };

    TlsLobbyStream();
    ~TlsLobbyStream();
    TlsLobbyStream(const TlsLobbyStream&) = delete;
    TlsLobbyStream& operator=(const TlsLobbyStream&) = delete;
    TlsLobbyStream(TlsLobbyStream&&) = delete;
    TlsLobbyStream& operator=(TlsLobbyStream&&) = delete;

#ifdef HK_LOBBY_TLS_TESTING
    // 試験バイナリだけでSSPI (Windows Security Support Provider Interface) を置換する。
    // 本番には信頼方式の変更や証明書検証の省略を指定するAPIを公開しない。
    explicit TlsLobbyStream(SecurityFunctionTableW& _testFunctions);
#endif

#ifdef HK_LOBBY_TLS_INTEROP_TESTING
    // 専用試験ビルドだけで使用する。OS信頼ストアを変更せず、Windowsの証明書検証を行う。
    // nullの検証器では起動を拒否し、未検証の接続を成功として公開しない。
    using InteropCertificateValidator = long (*)(CtxtHandle&, const std::wstring&);
    static void SetInteropCertificateValidatorForTests(InteropCertificateValidator _validator);
    static std::uint64_t GetInteropPostHandshakeCountForTests();
#endif

    // 証明書と照合するホスト名を受け取る。ソケットの接続先は呼び出し側が選ぶ。
    bool Start(std::string_view _host, std::uint32_t _handshakeTimeoutMilliseconds);
    // TCPで受信したバイト列を渡す。未完成のTLSレコードは次回まで内部に保持する。
    bool FeedCiphertext(std::span<const std::uint8_t> _bytes);
    // 平文を最大1レコード分だけ取り込み、そのバイト数を返す。送信待ちのレコードがあれば0を返す。
    std::size_t QueuePlaintext(std::span<const std::uint8_t> _bytes);
    // 暗号文の未送信部分を借用する。ソケットが受け付けたバイト数だけConsumeOutputで進める。
    std::span<const std::uint8_t> PendingOutput() const;
    bool ConsumeOutput(std::size_t _byteCount);
    // 復号済みの平文を取り出し、ロビーのフレーム復元器で扱えるようにする。
    std::vector<std::uint8_t> TakePlaintext();

    // 受信がない間も、ハンドシェイク期限とキャンセルを確認する。
    bool CheckProgress(bool _isCanceled);
    void FailSocket(int _socketError);
    // TCP切断を通知する。TLSの終了通知が届いていたかどうかで終了理由を区別する。
    void NotifyEof();
    bool BeginShutdown();
    void Reset();

    bool IsEstablished() const;
    bool IsPeerClosed() const;
    bool HasPlaintext() const;
    bool HasFailed() const;
    Error GetError() const;

private:
    enum class STATE
    {
        EMPTY,
        HANDSHAKING,
        ESTABLISHED,
        PEER_CLOSED,
        CLOSING,
        CLOSED,
        FAILED
    };

    static constexpr std::size_t MAX_BUFFER_BYTES = 256 * 1024;
    static constexpr unsigned long CONTEXT_FLAGS =
        ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY |
        ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_USE_SUPPLIED_CREDS;

    bool ProcessInput();
    bool HandshakeStep();
    bool DecryptRecord();
    bool CaptureOutput(SecBufferDesc& _output);
    bool PreserveExtra(const SecBufferDesc& _input, std::size_t _originalSize);
    bool Fail(FAILURE _reason, long _nativeStatus);
    void ReleaseSecurity();

    SecurityFunctionTableW* functions = nullptr;
    CredHandle credentials{};
    CtxtHandle context{};
    SecPkgContext_StreamSizes streamSizes{};
    bool isCredentialOwned = false;
    bool isContextOwned = false;
    // 証明書等の検証完了と、最後の認証トークンを送り終えた接続確立状態を区別する。
    bool isHandshakeValidated = false;
    bool isHandshakeStepNeeded = false;
    bool isPeerClosed = false;
    STATE state = STATE::EMPTY;
    Error error;
    std::wstring targetName;
    std::uint32_t handshakeTimeoutMilliseconds = 0;
    std::chrono::steady_clock::time_point handshakeDeadline;
    std::vector<std::uint8_t> encryptedInput;
    std::vector<std::uint8_t> encryptedOutput;
    std::vector<std::uint8_t> plaintext;
    std::size_t outputOffset = 0;

#ifdef HK_LOBBY_TLS_INTEROP_TESTING
    InteropCertificateValidator interopCertificateValidator = nullptr;
#endif
};
