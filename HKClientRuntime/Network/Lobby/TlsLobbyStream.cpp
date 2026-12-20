#include "TlsLobbyStream.h"

// SCH_CREDENTIALSにはUNICODE_STRINGが必要なため、SDKヘッダーの順序を固定する。
// clang-format off
#define SCHANNEL_USE_BLACKLISTS
#include <winternl.h>
#include <schannel.h>
// clang-format on

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>

#ifdef HK_LOBBY_TLS_INTEROP_TESTING
#include <atomic>
#endif

#pragma comment(lib, "secur32.lib")

namespace
{
#ifdef HK_LOBBY_TLS_INTEROP_TESTING
    std::atomic<TlsLobbyStream::InteropCertificateValidator> interopValidatorForTests{nullptr};
    std::atomic<std::uint64_t> interopPostHandshakeCountForTests{0};
#endif
    bool IsCertificateFailure(SECURITY_STATUS _status)
    {
        switch (_status)
        {
        case SEC_E_UNTRUSTED_ROOT:
        case SEC_E_CERT_EXPIRED:
        case SEC_E_WRONG_PRINCIPAL:
        case SEC_E_CERT_UNKNOWN:
        case CRYPT_E_REVOKED:
        case CERT_E_EXPIRED:
        case CERT_E_CN_NO_MATCH:
        case CERT_E_UNTRUSTEDROOT:
        case SEC_E_REVOCATION_OFFLINE_C:
            return true;
        default:
            return false;
        }
    }
} // namespace

std::string TlsLobbyStream::Error::Describe() const
{
    const char* description = "Lobby TLS error";
    switch (reason)
    {
    case FAILURE::NONE:
        // 成功状態には診断文を追加しない。
        return {};
    case FAILURE::CONFIGURATION:
        description = "Invalid lobby TLS configuration";
        break;
    case FAILURE::CREDENTIALS:
        description = "Windows TLS credentials unavailable";
        break;
    case FAILURE::CERTIFICATE:
        description = "Lobby TLS certificate validation failed";
        break;
    case FAILURE::HANDSHAKE:
        description = "Lobby TLS handshake failed";
        break;
    case FAILURE::RECORD:
        description = "Invalid lobby TLS record";
        break;
    case FAILURE::PEER_CLOSED:
        description = "Lobby TLS connection closed by server";
        break;
    case FAILURE::TRUNCATED:
        description = "Lobby TLS connection ended without close_notify";
        break;
    case FAILURE::TIMEOUT:
        description = "Lobby TLS handshake timed out";
        break;
    case FAILURE::CANCELED:
        description = "Lobby TLS connection canceled";
        break;
    case FAILURE::SOCKET_IO:
        description = "Lobby TLS socket failed";
        break;
    }

    std::ostringstream message;
    message << description << " (0x" << std::hex << std::setw(8) << std::setfill('0')
            << static_cast<unsigned long>(nativeStatus) << ").";
    return message.str();
}

#ifdef HK_LOBBY_TLS_INTEROP_TESTING
void TlsLobbyStream::SetInteropCertificateValidatorForTests(InteropCertificateValidator _validator)
{
    interopValidatorForTests.store(_validator);
}

std::uint64_t TlsLobbyStream::GetInteropPostHandshakeCountForTests()
{
    return interopPostHandshakeCountForTests.load();
}
#endif

TlsLobbyStream::TlsLobbyStream() : functions(InitSecurityInterfaceW())
{
    SecInvalidateHandle(&credentials);
    SecInvalidateHandle(&context);
}

#ifdef HK_LOBBY_TLS_TESTING
TlsLobbyStream::TlsLobbyStream(SecurityFunctionTableW& _testFunctions) : functions(&_testFunctions)
{
    SecInvalidateHandle(&credentials);
    SecInvalidateHandle(&context);
}
#endif

TlsLobbyStream::~TlsLobbyStream()
{
    ReleaseSecurity();
}

void TlsLobbyStream::ReleaseSecurity()
{
    if (isContextOwned)
    {
        // 資格情報より先に、それを参照する接続コンテキストを解放する。
        functions->DeleteSecurityContext(&context);
        isContextOwned = false;
        SecInvalidateHandle(&context);
    }

    if (isCredentialOwned)
    {
        functions->FreeCredentialsHandle(&credentials);
        isCredentialOwned = false;
        SecInvalidateHandle(&credentials);
    }
}

void TlsLobbyStream::Reset()
{
    ReleaseSecurity();
    encryptedInput.clear();
    encryptedOutput.clear();
    plaintext.clear();
    targetName.clear();
    streamSizes = {};
    outputOffset = 0;
    isHandshakeValidated = false;
    isHandshakeStepNeeded = false;
    isPeerClosed = false;
    state = STATE::EMPTY;
    error = {};
}

bool TlsLobbyStream::Fail(FAILURE _reason, long _nativeStatus)
{
    // 失敗したTLS接続の平文・暗号文・認証状態を、次の接続へ持ち越さない。
    Reset();
    error = {_reason, _nativeStatus};
    state = STATE::FAILED;
    return false;
}

bool TlsLobbyStream::Start(std::string_view _host, std::uint32_t _handshakeTimeoutMilliseconds)
{
    Reset();
    if (functions == nullptr)
    {
        // WindowsのTLSプロバイダーを取得できないため、接続を開始しない。
        return Fail(FAILURE::CREDENTIALS, SEC_E_SECPKG_NOT_FOUND);
    }
    if (_host.empty())
    {
        // 検証対象名を省略すると接続先照合が成立しないため拒否する。
        return Fail(FAILURE::CONFIGURATION, SEC_E_WRONG_PRINCIPAL);
    }
    if (_host.size() > 255)
    {
        // ホスト名の上限を超える入力をSSPIへ渡さない。
        return Fail(FAILURE::CONFIGURATION, SEC_E_WRONG_PRINCIPAL);
    }
    if (_handshakeTimeoutMilliseconds == 0)
    {
        // 無期限の確立待ちを許可しない。
        return Fail(FAILURE::CONFIGURATION, SEC_E_INVALID_PARAMETER);
    }
    for (const unsigned char character : _host)
    {
        if (character <= 32)
        {
            // NULを含む制御文字で、SSPIと呼び出し側の対象名が食い違わないようにする。
            return Fail(FAILURE::CONFIGURATION, SEC_E_WRONG_PRINCIPAL);
        }
        if (character >= 127)
        {
            // DNS名は呼び出し側でASCII表記に確定させる。ここでは暗黙変換しない。
            return Fail(FAILURE::CONFIGURATION, SEC_E_WRONG_PRINCIPAL);
        }
    }

    targetName.assign(_host.begin(), _host.end());
    handshakeTimeoutMilliseconds = _handshakeTimeoutMilliseconds;
    handshakeDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(handshakeTimeoutMilliseconds);

    TLS_PARAMETERS protocols{};
    protocols.grbitDisabledProtocols =
        SP_PROT_SSL2_CLIENT | SP_PROT_SSL3_CLIENT | SP_PROT_TLS1_CLIENT | SP_PROT_TLS1_1_CLIENT;
    SCH_CREDENTIALS settings{};
    settings.dwVersion = SCH_CREDENTIALS_VERSION;
    // 標準のチェーン・期限・対象名検証を必須にし、利用者のクライアント証明書を自動送信しない。
    settings.dwFlags = SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
#ifdef HK_LOBBY_TLS_INTEROP_TESTING
    interopCertificateValidator = interopValidatorForTests.load();
    if (interopCertificateValidator == nullptr)
    {
        // 専用試験ビルドでも、実際のWindowsチェーン検証器がない接続は開始しない。
        return Fail(FAILURE::CONFIGURATION, SEC_E_NO_AUTHENTICATING_AUTHORITY);
    }
    // 試験用ルートをOSへ登録できないため、下の専用チェーン検証を確立成功の必須条件にする。
    // この分岐は本番ライブラリにコンパイルされず、本番の自動検証フラグは変更しない。
    settings.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
#endif
    settings.cTlsParameters = 1;
    settings.pTlsParameters = &protocols;
    TimeStamp expiry{};
    const auto status =
        functions->AcquireCredentialsHandleW(nullptr, const_cast<wchar_t*>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr,
                                             &settings, nullptr, nullptr, &credentials, &expiry);
    if (status != SEC_E_OK)
    {
        // 資格情報を取得できない状態で、平文の接続へ切り替えない。
        return Fail(FAILURE::CREDENTIALS, status);
    }

    isCredentialOwned = true;
    state = STATE::HANDSHAKING;
    isHandshakeStepNeeded = true;
    return ProcessInput();
}

bool TlsLobbyStream::CaptureOutput(SecBufferDesc& _output)
{
    bool isWithinLimit = true;
    for (unsigned long index = 0; index < _output.cBuffers; ++index)
    {
        auto& buffer = _output.pBuffers[index];
        if (buffer.pvBuffer == nullptr)
        {
            // SSPIが確保していない空バッファは解放対象ではない。
            continue;
        }

        if (buffer.BufferType == SECBUFFER_TOKEN)
        {
            if (buffer.cbBuffer > MAX_BUFFER_BYTES - encryptedOutput.size())
            {
                isWithinLimit = false;
            }
            else
            {
                const auto* begin = static_cast<const std::uint8_t*>(buffer.pvBuffer);
                encryptedOutput.insert(encryptedOutput.end(), begin, begin + buffer.cbBuffer);
            }
        }
        // 成功・失敗・ALERTのどれで返っても、SSPIの出力メモリは一度だけ解放する。
        functions->FreeContextBuffer(buffer.pvBuffer);
        buffer.pvBuffer = nullptr;
    }

    if (!isWithinLimit)
    {
        // 上限超過の出力は送信せず、取得済みのSSPIバッファを全て解放してから失敗させる。
        return Fail(FAILURE::RECORD, SEC_E_BUFFER_TOO_SMALL);
    }
    return true;
}

bool TlsLobbyStream::PreserveExtra(const SecBufferDesc& _input, std::size_t _originalSize)
{
    std::size_t extraSize = 0;
    for (unsigned long index = 0; index < _input.cBuffers; ++index)
    {
        if (_input.pBuffers[index].BufferType == SECBUFFER_EXTRA)
        {
            extraSize = _input.pBuffers[index].cbBuffer;
        }
    }
    if (extraSize > _originalSize)
    {
        // SSPIが示す余剰範囲が入力外なら、ポインタや長さを推測して処理しない。
        return Fail(FAILURE::RECORD, SEC_E_INVALID_TOKEN);
    }

    std::vector<std::uint8_t> remaining(encryptedInput.end() - extraSize, encryptedInput.end());
    encryptedInput.swap(remaining);
    return true;
}

bool TlsLobbyStream::HandshakeStep()
{
    const auto originalSize = encryptedInput.size();
    SecBuffer inputs[2] = {{static_cast<unsigned long>(originalSize), SECBUFFER_TOKEN, encryptedInput.data()},
                           {0, SECBUFFER_EMPTY, nullptr}};
    SecBufferDesc input{SECBUFFER_VERSION, 2, inputs};
    SecBuffer outputs[2] = {{0, SECBUFFER_TOKEN, nullptr}, {0, SECBUFFER_ALERT, nullptr}};
    SecBufferDesc output{SECBUFFER_VERSION, 2, outputs};
    unsigned long attributes = 0;
    TimeStamp expiry{};
    CtxtHandle* previousContext = nullptr;
    SecBufferDesc* handshakeInput = nullptr;
    if (isContextOwned)
    {
        // 初回は文脈も入力トークンもない。継続時だけ保持済みのTLS文脈と受信データを渡す。
        previousContext = &context;
        handshakeInput = &input;
    }

    const auto status = functions->InitializeSecurityContextW(&credentials, previousContext, targetName.data(),
                                                              CONTEXT_FLAGS, 0, SECURITY_NATIVE_DREP, handshakeInput, 0,
                                                              &context, &output, &attributes, &expiry);
    if (SecIsValidHandle(&context))
    {
        // 後段で失敗しても、途中まで作成されたコンテキストを解放する。
        isContextOwned = true;
    }
    if (!CaptureOutput(output))
    {
        // 出力確保の上限検査が失敗しており、この認証状態を継続しない。
        return false;
    }
    isHandshakeStepNeeded = false;
    if (status == SEC_E_INCOMPLETE_MESSAGE)
    {
        // 不足バイト数をメッセージ長と誤認しない。既存入力を保持して次の受信を待つ。
        return true;
    }
    if (status != SEC_E_OK)
    {
        if (status != SEC_I_CONTINUE_NEEDED)
        {
            // クライアント証明書要求や検証失敗も上位へ返し、検証省略で再試行しない。
            if (IsCertificateFailure(status))
            {
                // システムの証明書検証結果を、呼び出し側の診断へ残す。
                return Fail(FAILURE::CERTIFICATE, status);
            }
            return Fail(FAILURE::HANDSHAKE, status);
        }
    }
    if (!PreserveExtra(input, originalSize))
    {
        // 受理済み部分と次レコードの境界を検証できないため中止する。
        return false;
    }
    if (status == SEC_I_CONTINUE_NEEDED)
    {
        // 相手の次トークンが必要。余剰入力があればProcessInputでそのまま解析する。
        return true;
    }
    if ((attributes & ISC_RET_CONFIDENTIALITY) == 0)
    {
        // 暗号化を提供しない認証コンテキストをTLS接続として公開しない。
        return Fail(FAILURE::HANDSHAKE, SEC_E_UNSUPPORTED_FUNCTION);
    }
    if ((attributes & ISC_RET_STREAM) == 0)
    {
        // ストリーム向けのレコード処理が保証されない場合は使用しない。
        return Fail(FAILURE::HANDSHAKE, SEC_E_UNSUPPORTED_FUNCTION);
    }
#ifdef HK_LOBBY_TLS_INTEROP_TESTING
    const auto validationStatus = interopCertificateValidator(context, targetName);
    if (validationStatus != SEC_E_OK)
    {
        // 相互接続試験も実際のチェーン・期限・接続先検証を通す。失敗時は最終トークンも破棄する。
        return Fail(FAILURE::CERTIFICATE, validationStatus);
    }
#endif
    const auto queryStatus = functions->QueryContextAttributesW(&context, SECPKG_ATTR_STREAM_SIZES, &streamSizes);
    if (queryStatus != SEC_E_OK)
    {
        // ヘッダー・本文・トレーラーの必要サイズが不明なまま送信しない。
        return Fail(FAILURE::HANDSHAKE, queryStatus);
    }
    if (streamSizes.cbMaximumMessage == 0)
    {
        // 本文を一切送れないサイズ通知は、有効なストリーム設定として採用しない。
        return Fail(FAILURE::HANDSHAKE, SEC_E_INVALID_TOKEN);
    }
    if (streamSizes.cbMaximumMessage > MAX_BUFFER_BYTES)
    {
        // SSPIの戻り値でも、アプリケーションの確保上限を超えて使用しない。
        return Fail(FAILURE::HANDSHAKE, SEC_E_BUFFER_TOO_SMALL);
    }
    if (streamSizes.cbHeader > MAX_BUFFER_BYTES - streamSizes.cbMaximumMessage)
    {
        // 加算前に検査し、サイズの桁あふれと過大な確保を防ぐ。
        return Fail(FAILURE::HANDSHAKE, SEC_E_BUFFER_TOO_SMALL);
    }
    if (streamSizes.cbTrailer > MAX_BUFFER_BYTES - streamSizes.cbMaximumMessage - streamSizes.cbHeader)
    {
        // 本文とヘッダーを差し引いた残りの範囲内に、トレーラーも収める。
        return Fail(FAILURE::HANDSHAKE, SEC_E_BUFFER_TOO_SMALL);
    }
    if (std::chrono::steady_clock::now() >= handshakeDeadline)
    {
        // 同期のWindows証明書検証から戻るまでに期限を超えた場合も、JOINを許可しない。
        return Fail(FAILURE::TIMEOUT, SEC_E_CONTEXT_EXPIRED);
    }

    // 最終認証トークンの送信が残る場合は、送信完了までアプリケーションデータを許可しない。
    isHandshakeValidated = true;
    if (encryptedOutput.empty())
    {
        state = STATE::ESTABLISHED;
    }
    return true;
}

bool TlsLobbyStream::DecryptRecord()
{
    const auto originalSize = encryptedInput.size();
    SecBuffer buffers[4] = {{static_cast<unsigned long>(originalSize), SECBUFFER_DATA, encryptedInput.data()},
                            {0, SECBUFFER_EMPTY, nullptr},
                            {0, SECBUFFER_EMPTY, nullptr},
                            {0, SECBUFFER_EMPTY, nullptr}};
    SecBufferDesc input{SECBUFFER_VERSION, 4, buffers};
    const auto status = functions->DecryptMessage(&context, &input, 0, nullptr);
    if (status == SEC_E_INCOMPLETE_MESSAGE)
    {
        // TLSレコードが未完成なので、平文を公開せず暗号文を次の受信へ持ち越す。
        return true;
    }
    if (status != SEC_E_OK)
    {
        if (status != SEC_I_CONTEXT_EXPIRED)
        {
            if (status != SEC_I_RENEGOTIATE)
            {
                // 改ざん・順序不整合などの復号失敗は接続全体を終了する。
                return Fail(FAILURE::RECORD, status);
            }
        }
    }

    for (const auto& buffer : buffers)
    {
        if (buffer.BufferType != SECBUFFER_DATA)
        {
            // ヘッダー・トレーラー・余剰暗号文はロビーの平文として渡さない。
            continue;
        }
        if (buffer.cbBuffer == 0)
        {
            continue;
        }
        const auto begin = reinterpret_cast<std::uintptr_t>(encryptedInput.data());
        const auto data = reinterpret_cast<std::uintptr_t>(buffer.pvBuffer);
        if (data < begin)
        {
            // 復号結果が所有する入力領域より前を指すため、参照しない。
            return Fail(FAILURE::RECORD, SEC_E_INVALID_TOKEN);
        }
        if (data - begin > originalSize)
        {
            // 入力領域の末尾を超えるポインタを平文として公開しない。
            return Fail(FAILURE::RECORD, SEC_E_INVALID_TOKEN);
        }
        if (buffer.cbBuffer > originalSize - (data - begin))
        {
            // 平文長が入力領域の外にはみ出すため、参照しない。
            return Fail(FAILURE::RECORD, SEC_E_INVALID_TOKEN);
        }
        if (buffer.cbBuffer > MAX_BUFFER_BYTES - plaintext.size())
        {
            // 未回収の平文も含め、バッファの確保上限を守る。
            return Fail(FAILURE::RECORD, SEC_E_BUFFER_TOO_SMALL);
        }
        const auto* bytes = static_cast<const std::uint8_t*>(buffer.pvBuffer);
        plaintext.insert(plaintext.end(), bytes, bytes + buffer.cbBuffer);
    }
    if (!PreserveExtra(input, originalSize))
    {
        // 次レコードの境界を確定できず、受信状態を継続できない。
        return false;
    }
    if (status == SEC_I_CONTEXT_EXPIRED)
    {
        // close_notifyは認証済み終了。TCPのEOFだけで終わった接続とは区別する。
        isPeerClosed = true;
        state = STATE::PEER_CLOSED;
        return true;
    }
    if (status == SEC_I_RENEGOTIATE)
    {
#ifdef HK_LOBBY_TLS_INTEROP_TESTING
        // 暗号文やトークン内容を記録せず、実Schannelが後続認証へ戻った回数だけを測る。
        interopPostHandshakeCountForTests.fetch_add(1);
#endif
        // TLS 1.3の後続ハンドシェイクもSSPIへ戻す。ゲームフレームとして解釈しない。
        state = STATE::HANDSHAKING;
        isHandshakeValidated = false;
        isHandshakeStepNeeded = true;
        handshakeDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(handshakeTimeoutMilliseconds);
        return true;
    }
    if (encryptedInput.size() >= originalSize)
    {
        // 入力が減らない成功を繰り返してワーカーを占有しない。
        return Fail(FAILURE::RECORD, SEC_E_INVALID_TOKEN);
    }
    return true;
}

bool TlsLobbyStream::ProcessInput()
{
    while (PendingOutput().empty())
    {
        const auto originalSize = encryptedInput.size();
        if (state == STATE::HANDSHAKING)
        {
            if (encryptedInput.empty())
            {
                if (!isHandshakeStepNeeded)
                {
                    // 相手からの新しい認証データが届くまで待つ。
                    return true;
                }
            }
            if (!HandshakeStep())
            {
                // 認証失敗後の入力を平文として解析しない。
                return false;
            }
        }
        else if (state == STATE::ESTABLISHED)
        {
            if (encryptedInput.empty())
            {
                // 現在の受信分を全て消費した。
                return true;
            }
            if (!DecryptRecord())
            {
                // レコード検証に失敗した接続で、後続データを処理しない。
                return false;
            }
        }
        else
        {
            // 終了中・未開始・失敗後には追加の復号をしない。
            return state != STATE::FAILED;
        }
        if (encryptedInput.size() == originalSize)
        {
            if (!isHandshakeStepNeeded)
            {
                // SEC_E_INCOMPLETE_MESSAGEでは同じ入力を再試行せず、受信を待つ。
                return true;
            }
        }
    }
    return true;
}

bool TlsLobbyStream::FeedCiphertext(std::span<const std::uint8_t> _bytes)
{
    if (state == STATE::FAILED)
    {
        // 最初のエラーを保持し、後続データで成功へ戻さない。
        return false;
    }
    if (_bytes.size() > MAX_BUFFER_BYTES - encryptedInput.size())
    {
        // 分割受信の蓄積も上限に含め、巨大な入力を確保する前に止める。
        return Fail(FAILURE::RECORD, SEC_E_BUFFER_TOO_SMALL);
    }
    encryptedInput.insert(encryptedInput.end(), _bytes.begin(), _bytes.end());
    return ProcessInput();
}

std::size_t TlsLobbyStream::QueuePlaintext(std::span<const std::uint8_t> _bytes)
{
    if (!IsEstablished())
    {
        // 認証未完了・再認証中・終了後には平文を受け付けない。
        return 0;
    }
    if (!PendingOutput().empty())
    {
        // 一部送信中の暗号文を作り直すとTLSの送信順序が壊れるため、そのまま保持する。
        return 0;
    }
    if (_bytes.empty())
    {
        // 空の平文のためにTLSレコードを生成しない。
        return 0;
    }
    const auto count = std::min<std::size_t>(_bytes.size(), streamSizes.cbMaximumMessage);
    std::vector<std::uint8_t> record(streamSizes.cbHeader + count + streamSizes.cbTrailer);
    std::memcpy(record.data() + streamSizes.cbHeader, _bytes.data(), count);
    SecBuffer buffers[4] = {
        {streamSizes.cbHeader, SECBUFFER_STREAM_HEADER, record.data()},
        {static_cast<unsigned long>(count), SECBUFFER_DATA, record.data() + streamSizes.cbHeader},
        {streamSizes.cbTrailer, SECBUFFER_STREAM_TRAILER, record.data() + streamSizes.cbHeader + count},
        {0, SECBUFFER_EMPTY, nullptr}};
    SecBufferDesc output{SECBUFFER_VERSION, 4, buffers};
    const auto status = functions->EncryptMessage(&context, 0, &output, 0);
    if (status != SEC_E_OK)
    {
        Fail(FAILURE::RECORD, status);
        return 0;
    }
    // 実際のトレーラー長は予約長より短い場合がある。戻された3領域だけを連結する。
    for (std::size_t index = 0; index < 3; ++index)
    {
        const auto* begin = static_cast<const std::uint8_t*>(buffers[index].pvBuffer);
        encryptedOutput.insert(encryptedOutput.end(), begin, begin + buffers[index].cbBuffer);
    }
    return count;
}

std::span<const std::uint8_t> TlsLobbyStream::PendingOutput() const
{
    return std::span<const std::uint8_t>(encryptedOutput).subspan(outputOffset);
}

bool TlsLobbyStream::ConsumeOutput(std::size_t _byteCount)
{
    if (_byteCount > PendingOutput().size())
    {
        // 実際の未送信範囲を超える進捗を受け入れない。
        return Fail(FAILURE::RECORD, SEC_E_INVALID_PARAMETER);
    }
    outputOffset += _byteCount;
    if (outputOffset < encryptedOutput.size())
    {
        // 部分送信では残りをそのまま次のsendへ渡す。
        return true;
    }

    encryptedOutput.clear();
    outputOffset = 0;
    if (state == STATE::CLOSING)
    {
        ReleaseSecurity();
        state = STATE::CLOSED;
        return true;
    }
    if (state == STATE::HANDSHAKING)
    {
        if (isHandshakeValidated)
        {
            if (!CheckProgress(false))
            {
                // 最終認証トークンの部分送信中に期限を超えた場合も、JOINを許可しない。
                return false;
            }
            state = STATE::ESTABLISHED;
        }
    }
    return ProcessInput();
}

std::vector<std::uint8_t> TlsLobbyStream::TakePlaintext()
{
    std::vector<std::uint8_t> result;
    result.swap(plaintext);
    return result;
}

bool TlsLobbyStream::CheckProgress(bool _isCanceled)
{
    if (HasFailed())
    {
        // 以前の失敗を保持し、接続を再開しない。
        return false;
    }
    if (_isCanceled)
    {
        // キャンセルはネットワーク応答を待たずに、所有するTLSリソースを解放する。
        return Fail(FAILURE::CANCELED, SEC_E_CONTEXT_EXPIRED);
    }
    if (isPeerClosed)
    {
        // 認証完了と同時にclose_notifyを受けた場合も、確立待ちを継続しない。
        // 終了応答を送れるよう、ここではコンテキストの所有権を保持する。
        return false;
    }
    if (state == STATE::HANDSHAKING)
    {
        if (std::chrono::steady_clock::now() >= handshakeDeadline)
        {
            // 相手の応答を待つ期限が切れたので、TLS状態を解放する。
            return Fail(FAILURE::TIMEOUT, SEC_E_CONTEXT_EXPIRED);
        }
    }
    return true;
}

void TlsLobbyStream::FailSocket(int _socketError)
{
    if (HasFailed())
    {
        // 接続を閉じた結果のソケットエラーで、元の証明書・レコードの診断を上書きしない。
        return;
    }
    Fail(FAILURE::SOCKET_IO, _socketError);
}

void TlsLobbyStream::NotifyEof()
{
    if (HasFailed())
    {
        // 終了済みの接続では、最初に確定した失敗理由を保持する。
        return;
    }
    if (!isPeerClosed)
    {
        // close_notifyを受けずにEOFになった場合、暗号化ストリームの正常完了と見なさない。
        Fail(FAILURE::TRUNCATED, SEC_E_MESSAGE_ALTERED);
    }
}

bool TlsLobbyStream::BeginShutdown()
{
    if (!isContextOwned)
    {
        // 未確立・解放済みの接続には送信する終了トークンがない。
        return false;
    }
    if (state == STATE::CLOSING)
    {
        // 作成済みの終了通知を再生成せず、現在の送信途中を維持する。
        return true;
    }
    if (!PendingOutput().empty())
    {
        // アプリケーションの送信途中をclose_notifyで上書きしない。呼び出し側が先に排出する。
        return false;
    }
    if (state != STATE::ESTABLISHED)
    {
        if (state != STATE::PEER_CLOSED)
        {
            // 認証途中のキャンセルにはResetを使い、未認証状態の終了応答を作らない。
            return false;
        }
    }
    unsigned long shutdown = SCHANNEL_SHUTDOWN;
    SecBuffer token{sizeof(shutdown), SECBUFFER_TOKEN, &shutdown};
    SecBufferDesc control{SECBUFFER_VERSION, 1, &token};
    const auto controlStatus = functions->ApplyControlToken(&context, &control);
    if (controlStatus != SEC_E_OK)
    {
        // SSPIが終了制御を受理していないので、終了通知を推測で作らない。
        return Fail(FAILURE::RECORD, controlStatus);
    }
    SecBuffer outputs[2] = {{0, SECBUFFER_TOKEN, nullptr}, {0, SECBUFFER_ALERT, nullptr}};
    SecBufferDesc output{SECBUFFER_VERSION, 2, outputs};
    unsigned long attributes = 0;
    const auto status = functions->InitializeSecurityContextW(&credentials, &context, targetName.data(), CONTEXT_FLAGS,
                                                              0, SECURITY_NATIVE_DREP, nullptr, 0, &context, &output,
                                                              &attributes, nullptr);
    if (!CaptureOutput(output))
    {
        // 終了通知の取得にも失敗したため、送信を続けない。
        return false;
    }
    if (status != SEC_E_OK)
    {
        if (status != SEC_I_CONTEXT_EXPIRED)
        {
            // 生成できなかった終了通知を、送信済みとして扱わない。
            return Fail(FAILURE::RECORD, status);
        }
    }
    state = STATE::CLOSING;
    // 出力のない終了も同じ経路で解放し、Resetやデストラクターとの二重解放を避ける。
    return ConsumeOutput(0);
}

bool TlsLobbyStream::IsEstablished() const
{
    return state == STATE::ESTABLISHED;
}

bool TlsLobbyStream::IsPeerClosed() const
{
    return isPeerClosed;
}

bool TlsLobbyStream::HasPlaintext() const
{
    return !plaintext.empty();
}

bool TlsLobbyStream::HasFailed() const
{
    return state == STATE::FAILED;
}

TlsLobbyStream::Error TlsLobbyStream::GetError() const
{
    if (isPeerClosed)
    {
        if (error.reason == FAILURE::NONE)
        {
            // 認証済み終了を、理由のない接続失敗として返さない。
            return {FAILURE::PEER_CLOSED, SEC_I_CONTEXT_EXPIRED};
        }
    }
    return error;
}
