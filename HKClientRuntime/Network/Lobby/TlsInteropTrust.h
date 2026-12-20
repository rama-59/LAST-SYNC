#pragma once

#if !defined(HK_LOBBY_TLS_INTEROP_TESTING)
#error Memory-only interoperability trust must not be included in production.
#endif

#include "TlsLobbyStream.h"
#include <wincrypt.h>
#include <atomic>
#include <mutex>

// OSの証明書ストアには書き込まない。専用実行ファイル一つの寿命だけ有効な信頼設定。
class TlsInteropTrust final
{
public:
    ~TlsInteropTrust();
    TlsInteropTrust() = default;
    TlsInteropTrust(const TlsInteropTrust&) = delete;
    TlsInteropTrust& operator=(const TlsInteropTrust&) = delete;

    bool Initialize(const std::string& _base64Root);
    static long Validate(CtxtHandle& _context, const std::wstring& _targetName);

private:
    long ValidatePeer(CtxtHandle& _context, const std::wstring& _targetName);
    static std::atomic<TlsInteropTrust*> activeTrust;
    HCERTSTORE rootStore = nullptr;
    HCERTCHAINENGINE chainEngine = nullptr;
    bool isActive = false;
};
