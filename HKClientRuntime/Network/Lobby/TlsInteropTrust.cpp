#include "TlsInteropTrust.h"
#include <minschannel.h>
#include <schannel.h>

#include <iostream>
#include <memory>
#include <syncstream>

#pragma comment(lib, "crypt32.lib")

namespace
{
    long CertificateApiFailure()
    {
        const auto status = GetLastError();
        if (status == ERROR_SUCCESS)
        {
            // API失敗時に診断値がない場合も、検証成功の0を返さない。
            return SEC_E_CERT_UNKNOWN;
        }
        return static_cast<long>(status);
    }
} // namespace

std::atomic<TlsInteropTrust*> TlsInteropTrust::activeTrust{nullptr};

TlsInteropTrust::~TlsInteropTrust()
{
    // 呼び出し側は全クライアントの終了後に、この試験用検証器を破棄する。
    if (isActive)
    {
        TlsLobbyStream::SetInteropCertificateValidatorForTests(nullptr);
        activeTrust.store(nullptr);
    }
    if (chainEngine != nullptr)
    {
        CertFreeCertificateChainEngine(chainEngine);
    }
    if (rootStore != nullptr)
    {
        CertCloseStore(rootStore, 0);
    }
}

bool TlsInteropTrust::Initialize(const std::string& _base64Root)
{
    if (rootStore != nullptr)
    {
        // 同じ検証器へ再設定して、稼働中のクライアントの信頼先を変更しない。
        return false;
    }
    DWORD byteCount = 0;
    if (!CryptStringToBinaryA(_base64Root.c_str(), static_cast<DWORD>(_base64Root.size()), CRYPT_STRING_BASE64, nullptr,
                              &byteCount, nullptr, nullptr))
    {
        // 公開ルートを解析できなければ、試験用の信頼設定を作らない。
        return false;
    }
    std::vector<std::uint8_t> rootBytes(byteCount);
    if (!CryptStringToBinaryA(_base64Root.c_str(), static_cast<DWORD>(_base64Root.size()), CRYPT_STRING_BASE64,
                              rootBytes.data(), &byteCount, nullptr, nullptr))
    {
        // 実データの復号にも成功するまで、信頼設定を有効にしない。
        return false;
    }
    rootStore = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
    if (rootStore == nullptr)
    {
        // 永続ストアへの代替保存は行わない。
        return false;
    }
    if (!CertAddEncodedCertificateToStore(rootStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, rootBytes.data(),
                                          byteCount, CERT_STORE_ADD_NEW, nullptr))
    {
        // ルートを保持できなければ、空の信頼設定による試験を開始しない。
        return false;
    }
    CERT_CHAIN_ENGINE_CONFIG engineConfig{};
    engineConfig.cbSize = sizeof(engineConfig);
    engineConfig.hExclusiveRoot = rootStore;
    // この試験は自己完結したCAだけを使う。URL取得もOS既定ルートへの依存も避ける。
    engineConfig.dwFlags = CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL | CERT_CHAIN_DISABLE_AIA;
    if (!CertCreateCertificateChainEngine(&engineConfig, &chainEngine))
    {
        // 排他的な検証エンジンを作れなければ、OS既定の信頼へ代替しない。
        return false;
    }
    TlsInteropTrust* expected = nullptr;
    if (!activeTrust.compare_exchange_strong(expected, this))
    {
        // クライアント稼働中に別の信頼設定へ差し替える使い方は拒否する。
        return false;
    }
    TlsLobbyStream::SetInteropCertificateValidatorForTests(Validate);
    isActive = true;
    return true;
}

long TlsInteropTrust::Validate(CtxtHandle& _context, const std::wstring& _targetName)
{
    auto* trust = activeTrust.load();
    if (trust == nullptr)
    {
        // 実際の検証器がなくなった場合も、検証成功を返さない。
        return SEC_E_NO_AUTHENTICATING_AUTHORITY;
    }
    return trust->ValidatePeer(_context, _targetName);
}

long TlsInteropTrust::ValidatePeer(CtxtHandle& _context, const std::wstring& _targetName)
{
    PCCERT_CONTEXT certificate = nullptr;
    const auto queryStatus = QueryContextAttributesW(&_context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &certificate);
    if (queryStatus != SEC_E_OK)
    {
        // Schannelが受信した実サーバー証明書を取得できなければ拒否する。
        return queryStatus;
    }
    const std::unique_ptr<const CERT_CONTEXT, decltype(&CertFreeCertificateContext)> peer(certificate,
                                                                                          CertFreeCertificateContext);
    if (peer == nullptr)
    {
        // 検証対象の証明書がない接続を認証済みとして扱わない。
        return SEC_E_CERT_UNKNOWN;
    }
    CERT_CHAIN_PARA chainParameters{};
    chainParameters.cbSize = sizeof(chainParameters);
    char serverAuthenticationUsage[] = szOID_PKIX_KP_SERVER_AUTH;
    char* requestedUsages[] = {serverAuthenticationUsage};
    chainParameters.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
    chainParameters.RequestedUsage.Usage.cUsageIdentifier = 1;
    chainParameters.RequestedUsage.Usage.rgpszUsageIdentifier = requestedUsages;
    PCCERT_CHAIN_CONTEXT chainContext = nullptr;
    const DWORD chainFlags = CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL | CERT_CHAIN_DISABLE_AIA;
    if (!CertGetCertificateChain(chainEngine, peer.get(), nullptr, peer->hCertStore, &chainParameters, chainFlags,
                                 nullptr, &chainContext))
    {
        // 署名チェーンを構築できない状態を、信頼済みとして扱わない。
        return CertificateApiFailure();
    }
    const std::unique_ptr<const CERT_CHAIN_CONTEXT, decltype(&CertFreeCertificateChain)> chain(
        chainContext, CertFreeCertificateChain);
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA sslPolicy{};
    sslPolicy.cbSize = sizeof(sslPolicy);
    sslPolicy.dwAuthType = AUTHTYPE_SERVER;
    sslPolicy.fdwChecks = 0; // 期限・名前・信頼・用途の無視フラグは設定しない。
    sslPolicy.pwszServerName = const_cast<wchar_t*>(_targetName.c_str());
    CERT_CHAIN_POLICY_PARA policyParameters{};
    policyParameters.cbSize = sizeof(policyParameters);
    policyParameters.pvExtraPolicyPara = &sslPolicy;
    CERT_CHAIN_POLICY_STATUS policyStatus{};
    policyStatus.cbSize = sizeof(policyStatus);
    if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain.get(), &policyParameters, &policyStatus))
    {
        // ポリシー検証APIの失敗では、未確定のdwErrorを成功値として返さない。
        return CertificateApiFailure();
    }

    // API呼び出しの成功と、証明書検証の成功は別。dwErrorが0であることまで必須にする。
    const auto status = static_cast<long>(policyStatus.dwError);
    SecPkgContext_ConnectionInfo connectionInfo{};
    const auto connectionStatus = QueryContextAttributesW(&_context, SECPKG_ATTR_CONNECTION_INFO, &connectionInfo);
    DWORD protocol = 0;
    if (connectionStatus == SEC_E_OK)
    {
        // 接続情報を取得できた場合だけ、実際に合意したTLSバージョンを記録する。
        protocol = connectionInfo.dwProtocol;
    }

    std::string asciiTarget;
    for (const auto character : _targetName)
    {
        // TlsLobbyStream::StartはASCIIの接続先だけを受理するため、ログ用に明示変換できる。
        asciiTarget.push_back(static_cast<char>(character));
    }
    std::osyncstream(std::cout) << "CERTIFICATE target=" << asciiTarget << " status=0x" << std::hex
                                << policyStatus.dwError << " chain_status=0x" << chain->TrustStatus.dwErrorStatus
                                << " protocol=0x" << protocol << '\n';
    return status;
}
