// 【アドレス表現の使い分け】
// NetworkEndpointは文字列IPとポート、sockaddrはOSの通信APIに渡すバイナリ形式です。
// SocketEndpointKeyは同じ通信相手かを照合するためのキーで、文字列の省略表記に影響されません。
// IPv4-mapped IPv6はIPv4を「::ffff:IPv4」の形で格納する表現です。
// IPv6ソケットでIPv4も扱うため、IPv4とmapped IPv4が同じキーになるように揃えます。

#include "SocketAddressUtility.h"

#include <cstring>

#ifdef _WIN32
#pragma comment(lib, "Ws2_32.lib")
#endif

namespace
{
    // IPv6アドレスがIPv4埋め込み形式か判定する関数
    // 先頭10バイトが0、続く2バイトが0xffかを調べます。
    bool IsIpv4Mapped(const in6_addr& _address)
    {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&_address);
        for (int index = 0; index < 10; ++index)
        {
            if (bytes[index] != 0)
            {
                return false;
            }
        }
        return bytes[10] == 0xff && bytes[11] == 0xff;
    }
}

// 通信先の照合キーからハッシュ値を作る関数
// アドレス全バイト・スコープID・ポートを順に混ぜ、ハッシュ表の検索値を返します。
std::size_t SocketEndpointKeyHash::operator()(const SocketEndpointKey& _key) const noexcept
{
    // ハッシュ表で候補を探すため、IPの各バイト・スコープ・ポートを順に混ぜます。
    // ハッシュは検索用であり、相手の認証や通信内容の暗号化には使いません。
    std::size_t result = 1469598103934665603ull;
    for (const std::uint8_t value : _key.m_address)
    {
        result = (result ^ value) * 1099511628211ull;
    }
    result = (result ^ _key.m_scopeId) * 1099511628211ull;
    return (result ^ _key.m_port) * 1099511628211ull;
}

// 表記の違いに依存しない、IP・スコープ・ポートの照合キーを作ります。
// IPv4をmapped形式へ揃え、IPv6のスコープとホスト順のポートをキーへ保存します。
SocketEndpointKey CreateSocketEndpointKey(const sockaddr_storage& _address)
{
    SocketEndpointKey key{};
    if (_address.ss_family == AF_INET)
    {
        const auto& ipv4 = reinterpret_cast<const sockaddr_in&>(_address);
        // IPv4もIPv4-mapped IPv6の形へ揃え、dual-stack受信時と同じ相手として照合します。
        key.m_address[10] = 0xff;
        key.m_address[11] = 0xff;
        std::memcpy(key.m_address.data() + 12, &ipv4.sin_addr, 4);
        // ソケットのポートはネットワークバイト順なので、キーにはCPUで比較できる通常の整数へ戻して保存します。
        key.m_port = ntohs(ipv4.sin_port);
        return key;
    }
    if (_address.ss_family == AF_INET6)
    {
        const auto& ipv6 = reinterpret_cast<const sockaddr_in6&>(_address);
        std::memcpy(key.m_address.data(), &ipv6.sin6_addr, key.m_address.size());
        // IPv6のスコープはインターフェースを区別します。IPv4-mappedでは不要なので0に揃えます。
        if (IsIpv4Mapped(ipv6.sin6_addr))
        {
            key.m_scopeId = 0;
        }
        else
        {
            key.m_scopeId = ipv6.sin6_scope_id;
        }
        key.m_port = ntohs(ipv6.sin6_port);
    }
    return key;
}

// 数値IPをIPv6ソケット用の形式へ変換します。ホスト名のDNS解決は行いません。
// 数値IPv6を解析し、失敗時は数値IPv4をmapped形式へ変換してポートとともに格納します。
bool CreateSocketAddress(const NetworkEndpoint& _endpoint, sockaddr_in6& _outAddress)
{
    _outAddress = {};
    _outAddress.sin6_family = AF_INET6;
    // 送信時は逆に、アプリ内の整数ポートをOSが要求するネットワークバイト順へ変換します。
    _outAddress.sin6_port = htons(_endpoint.m_port);
    const std::string host = StripEndpointBrackets(_endpoint.m_ipAddress);
    addrinfo hints{};
    hints.ai_family = AF_INET6;
    hints.ai_socktype = SOCK_DGRAM;
    // 数値IPv6のスコープ指定もWinsockに解釈させ、名前解決による待ち時間を持ち込みません。
    hints.ai_flags = AI_NUMERICHOST;
    addrinfo* numericResult = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &numericResult) == 0)
    {
        const auto* numericAddress = reinterpret_cast<const sockaddr_in6*>(numericResult->ai_addr);
        _outAddress.sin6_addr = numericAddress->sin6_addr;
        _outAddress.sin6_scope_id = numericAddress->sin6_scope_id;
        freeaddrinfo(numericResult);
        return true;
    }

    // 数値IPv6でなければIPv4として解析し、dual-stack送信に使えるmapped形式へ変換します。
    in_addr ipv4{};
    if (inet_pton(AF_INET, host.c_str(), &ipv4) != 1)
    {
        return false;
    }
    auto* bytes = reinterpret_cast<std::uint8_t*>(&_outAddress.sin6_addr);
    bytes[10] = 0xff;
    bytes[11] = 0xff;
    std::memcpy(bytes + 12, &ipv4, sizeof(ipv4));
    return true;
}

// ソケットアドレスを表示・受け渡し用に戻します。mapped IPv4はIPv4表記に揃えます。
// アドレス族に応じて数値IP文字列とポートを取得し、IPv4埋め込み形式はIPv4表記へ戻します。
NetworkEndpoint CreateNetworkEndpoint(const sockaddr_storage& _address)
{
    NetworkEndpoint endpoint{};
    char host[NI_MAXHOST]{};
    if (_address.ss_family == AF_INET)
    {
        const auto& ipv4 = reinterpret_cast<const sockaddr_in&>(_address);
        inet_ntop(AF_INET, &ipv4.sin_addr, host, sizeof(host));
        endpoint.m_port = ntohs(ipv4.sin_port);
    }
    else if (_address.ss_family == AF_INET6)
    {
        const auto& ipv6 = reinterpret_cast<const sockaddr_in6&>(_address);
        // mapped IPv4は末尾4バイトからIPv4表記へ戻し、通常のIPv6はスコープを含む数値表記にします。
        if (IsIpv4Mapped(ipv6.sin6_addr))
        {
            inet_ntop(AF_INET, reinterpret_cast<const std::uint8_t*>(&ipv6.sin6_addr) + 12, host, sizeof(host));
        }
        else if (getnameinfo(reinterpret_cast<const sockaddr*>(&ipv6), sizeof(ipv6), host, sizeof(host), nullptr, 0, NI_NUMERICHOST) != 0)
        {
            return endpoint;
        }
        endpoint.m_port = ntohs(ipv6.sin6_port);
    }
    endpoint.m_ipAddress = host;
    return endpoint;
}

// IPv6はアドレス中にもコロンを含むため、角括弧でポート番号との境界を明示します。
// IPとポートを連結し、IPv6の場合はIPを角括弧で囲んだ文字列を返します。
std::string FormatEndpoint(const NetworkEndpoint& _endpoint)
{
    const std::string host = StripEndpointBrackets(_endpoint.m_ipAddress);
    if (host.find(':') == std::string::npos)
    {
        return host + ":" + std::to_string(_endpoint.m_port);
    }
    return "[" + host + "]:" + std::to_string(_endpoint.m_port);
}

// IP表記の外側の角括弧を除く関数
// 先頭が[かつ末尾が]の場合だけ両端を取り除き、それ以外は入力をそのまま返します。
std::string StripEndpointBrackets(const std::string& _host)
{
    if (_host.size() >= 2 && _host.front() == '[' && _host.back() == ']')
    {
        return _host.substr(1, _host.size() - 2);
    }
    return _host;
}

