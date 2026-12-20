#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

/** @brief IPv6形式へ正規化したソケットエンドポイントの検索キーです。 */
struct SocketEndpointKey
{
    std::array<std::uint8_t, 16> m_address{};
    std::uint32_t m_scopeId = 0;
    std::uint16_t m_port = 0;
    // 通信先キーの一致を判定する演算子
    // 既定のメンバー比較で、アドレス全体・スコープID・ポートの一致を調べます。
    bool operator==(const SocketEndpointKey&) const = default;
};

/** @brief SocketEndpointKey用のハッシュ関数です。 */
struct SocketEndpointKeyHash
{
    // 通信先キーのハッシュ値を計算する関数
    // アドレス・スコープID・ポートを混ぜ、候補のハッシュ検索へ使用します。
    std::size_t operator()(const SocketEndpointKey& _key) const noexcept;
};
