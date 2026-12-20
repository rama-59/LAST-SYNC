// ローカルネットワークアドレスの取得 API を定義します。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

/** @brief 表示用のグローバルIPv6アドレスです。 */
struct GlobalIPv6Address { std::string m_address; std::uint32_t m_preferredLifetimeSeconds = 0; };

/** @brief OS からローカルアドレスを取得します。 */
namespace LocalAddressQuery
{
    /**
     * @brief 外向き経路で選択されるLAN IPv4を返します。
     * @details UDP connect で経路を選び、getsockname で送信元アドレスを取得して文字列にします。
     * @return 見つかったIPv4です。
     */
    std::optional<std::string> GetRouteSelectedIPv4();
    /**
     * @brief グローバルIPv6アドレスを返します。
     * @details 稼働中アダプターから状態・有効期間・アドレス範囲を確認し、IPv6 と優先有効期間を返します。
     * @return PreferredLifetime付きの一覧です。
     */
    std::vector<GlobalIPv6Address> GetGlobalIPv6Addresses();
}
