// 【名前解決と候補の順序】
// ホスト名1つから複数のIPが返ることがあります。ResolveEndpointsはその一覧を取得します。
// OrderForHappyEyeballsはIPv6/IPv4を交互に並べ、片方が届かなくても別経路を早く試せるようにします。
// このファイルでは接続も送信もしません。候補を試す時刻はEndpointCandidateSetが管理します。

#include "AddressResolver.h"

#include "SocketAddressUtility.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_set>

#ifdef _WIN32
#pragma comment(lib, "Ws2_32.lib")
#endif

// ホスト名からUDP用のIPv4/IPv6候補を解決します。失敗時は空の一覧を返します。
// 表示用の角括弧を外してgetaddrinfoへ問い合わせ、各結果をNetworkEndpointへ変換します。
std::vector<NetworkEndpoint> ResolveEndpoints(const std::string& _host, std::uint16_t _port)
{
    addrinfo hints{};
    // アドレス族を限定せず取得し、優先順位やソケットとの互換性は呼び出し側で判断します。
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    addrinfo* rawResults = nullptr;
    const std::string portText = std::to_string(_port);
    // 設定欄の「[IPv6アドレス]」から表示用の括弧を外し、ポートも文字列にしてOSへ問い合わせます。
    if (getaddrinfo(StripEndpointBrackets(_host).c_str(), portText.c_str(), &hints, &rawResults) != 0)
    {
        return {};
    }
    // Winsockが確保した一覧を、途中で例外が発生した場合も必ず解放します。
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> results(rawResults, freeaddrinfo);
    std::vector<NetworkEndpoint> endpoints;
    // OSの結果は連結リストです。各要素をIPv4/IPv6共通の格納領域へコピーし、アプリ用の表現に戻します。
    for (const addrinfo* result = results.get(); result != nullptr; result = result->ai_next)
    {
        sockaddr_storage address{};
        std::memcpy(&address, result->ai_addr, (std::min)(sizeof(address), static_cast<std::size_t>(result->ai_addrlen)));
        endpoints.push_back(CreateNetworkEndpoint(address));
    }
    return endpoints;
}

// 重複を除き、IPv6、IPv4の順に交互に並べます。各アドレス族内の順序は維持します。
// IP・ポートの重複を除いてアドレス族別に分け、IPv6から1件ずつ交互に取り出します。
std::vector<NetworkEndpoint> OrderForHappyEyeballs(std::vector<NetworkEndpoint> _endpoints)
{
    std::vector<NetworkEndpoint> ipv4;
    std::vector<NetworkEndpoint> ipv6;
    std::unordered_set<std::string> seen;
    for (const NetworkEndpoint& endpoint : _endpoints)
    {
        // 同じIP・ポートが複数回解決されても試行を重複させません。insertのsecondは新規追加ならtrueです。
        if (!seen.insert(FormatEndpoint(endpoint)).second)
        {
            continue;
        }
        if (endpoint.m_ipAddress.find(':') == std::string::npos)
        {
            ipv4.push_back(endpoint);
        }
        else
        {
            ipv6.push_back(endpoint);
        }
    }
    std::vector<NetworkEndpoint> result;
    // 一方のアドレス族に候補が偏っていても、もう一方を早い段階で試せる順序にします。
    // 試行間隔の管理はEndpointCandidateSetに任せます。
    const std::size_t count = (std::max)(ipv4.size(), ipv6.size());
    for (std::size_t index = 0; index < count; ++index)
    {
        if (index < ipv6.size())
        {
            result.push_back(ipv6[index]);
        }
        if (index < ipv4.size())
        {
            result.push_back(ipv4[index]);
        }
    }
    return result;
}

