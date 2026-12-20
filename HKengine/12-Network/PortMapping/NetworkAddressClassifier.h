// IPv4 アドレスの到達性分類を定義します。
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

/** @brief IPv4 アドレスの分類です。 */
enum class NETWORK_ADDRESS_CLASS : std::uint8_t
{
    GLOBAL,
    PRIVATE,
    CARRIER_GRADE_NAT,
    LOOPBACK,
    LINK_LOCAL,
    RESERVED,
    INVALID
};

/** @brief IPv4 アドレスの分類を行う純粋関数群です。 */
namespace NetworkAddressClassifier
{
    /**
     * @brief 数値形式の IPv4 を分類します。
     * @details 先頭オクテットを比較して予約・プライベート・共有・ループバック・リンクローカルを分類します。
     * @param[in] _address 4オクテットのIPv4です。
     * @return 分類結果です。
     */
    NETWORK_ADDRESS_CLASS Classify(const std::array<std::uint8_t, 4>& _address) noexcept;
    /**
     * @brief 文字列形式の IPv4 を分類します。
     * @details 4オクテットに解析して数値版で判定し、形式が不正なら Invalid を返します。
     * @param[in] _address IPv4文字列です。
     * @return 分類結果です。
     */
    NETWORK_ADDRESS_CLASS Classify(std::string_view _address) noexcept;
    /**
     * @brief グローバル到達性が確認できないアドレスかを返します。
     * @details 渡された分類が Global 以外なら true を返します。
     * @param[in] _address 分類対象です。
     * @return 非グローバルまたは不正ならtrueです。
     */
    bool IsNonGlobal(NETWORK_ADDRESS_CLASS _address) noexcept;
}
