// 【公開設定に使う、このPC自身のIPを調べる】
// IPv4は経路選択で使われるローカルアドレス、IPv6は使用中アダプターに付いた公開候補を取得します。
// 取得できたIPはルーター設定の入力候補です。外部から到達できることまで確認する処理ではありません。

#include "LocalAddressQuery.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <array>
#include <memory>

#pragma comment(lib, "Iphlpapi.lib")
#pragma comment(lib, "Ws2_32.lib")

namespace
{
    /** @brief この照会中だけWinsockを初期化します。 */
    class WinsockScope final
    {
    public:
        /** @brief Winsock 2.2を初期化します。 */
        // WSAStartup の成功を記録し、このスコープで使う通信環境を準備します。
        WinsockScope() : m_isStarted(WSAStartup(MAKEWORD(2, 2), &m_data) == 0) {}
        /** @brief 成功時だけWinsockを解放します。 */
        // 初期化できた場合に限り WSACleanup を呼びます。
        ~WinsockScope()
        {
            if (m_isStarted)
            {
                WSACleanup();
            }
        }
        /** @brief 初期化成功を返します。 @return 成功ならtrueです。 */
        // 保存した Winsock 初期化結果を返します。
        bool IsStarted() const { return m_isStarted; }
    private:
        WSADATA m_data{};
        bool m_isStarted = false;
    };

    /** @brief IPv6がグローバルユニキャスト(2000::/3)か確認します。 @param[in] _address IPv6アドレスです。 @return 対象範囲ならtrueです。 */
    // 先頭バイトの上位3ビットを調べ、2000::/3 の範囲に一致するか返します。
    bool IsGlobalUnicast(const IN6_ADDR& _address) { return (_address.u.Byte[0] & 0xE0) == 0x20; }
}

// 外向き経路で使うローカル IPv4 を取得します。
// UDP connect で経路を選び、getsockname で送信元アドレスを取得して文字列にします。
std::optional<std::string> LocalAddressQuery::GetRouteSelectedIPv4()
{
    WinsockScope winsock;
    if (!winsock.IsStarted())
    {
        return std::nullopt;
    }
    SOCKET socketHandle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socketHandle == INVALID_SOCKET)
    {
        return std::nullopt;
    }

    // UDPのconnectでOSに経路を選ばせ、そのソケットのローカルIPをgetsocknameで取得します。
    // この関数はsendを呼ばず、相手とのHandshakeも行いません。宛先は経路選択のために使います。
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &destination.sin_addr);
    if (connect(socketHandle, reinterpret_cast<const sockaddr*>(&destination), sizeof(destination)) == SOCKET_ERROR)
    {
        closesocket(socketHandle);
        return std::nullopt;
    }

    sockaddr_in local{};
    int localLength = sizeof(local);
    const int result = getsockname(socketHandle, reinterpret_cast<sockaddr*>(&local), &localLength);
    closesocket(socketHandle);
    if (result == SOCKET_ERROR)
    {
        return std::nullopt;
    }

    char text[INET_ADDRSTRLEN]{};
    if (inet_ntop(AF_INET, &local.sin_addr, text, sizeof(text)))
    {
        return std::optional<std::string>{ text };
    }
    return std::nullopt;
}

// このPCで利用中のグローバル IPv6 候補を列挙します。
// 稼働中アダプターから状態・有効期間・アドレス範囲を確認し、IPv6 と優先有効期間を返します。
std::vector<GlobalIPv6Address> LocalAddressQuery::GetGlobalIPv6Addresses()
{
    // 最初の呼び出しで必要バッファ量を問い合わせ、その大きさを確保して2回目で一覧を取得します。
    ULONG size = 0;
    if (GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, nullptr, &size) != ERROR_BUFFER_OVERFLOW)
    {
        return {};
    }
    std::vector<std::byte> buffer(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    if (GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, adapters, &size) != NO_ERROR)
    {
        return {};
    }

    std::vector<GlobalIPv6Address> result;
    for (auto* adapter = adapters; adapter != nullptr; adapter = adapter->Next)
    {
        // 停止中のアダプターは除外し、その後にアドレスの状態・有効期間・アドレス範囲を確認します。
        if (adapter->OperStatus != IfOperStatusUp)
        {
            continue;
        }
        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next)
        {
            if (unicast->Address.iSockaddrLength < sizeof(sockaddr_in6)
                || (unicast->DadState != IpDadStatePreferred && unicast->DadState != IpDadStateDeprecated)
                || unicast->PreferredLifetime == 0)
            {
                continue;
            }
            const auto* address = reinterpret_cast<const sockaddr_in6*>(unicast->Address.lpSockaddr);
            if (address == nullptr || address->sin6_family != AF_INET6 || IN6_IS_ADDR_LOOPBACK(&address->sin6_addr)
                || IN6_IS_ADDR_LINKLOCAL(&address->sin6_addr) || IN6_IS_ADDR_MULTICAST(&address->sin6_addr)
                || !IsGlobalUnicast(address->sin6_addr))
            {
                continue;
            }
            char text[INET6_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET6, &address->sin6_addr, text, sizeof(text)))
            {
                result.push_back({ text, unicast->PreferredLifetime });
            }
        }
    }
    return result;
}
