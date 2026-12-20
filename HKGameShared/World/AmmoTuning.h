#pragma once

#include <cstdint>

/**
 * @brief サーバーとクライアントで共有する弾数・リロード設定です。
 */
namespace AmmoTuning
{
    inline constexpr std::uint16_t MAGAZINE_SIZE = 30; //!< 1マガジンへ装填できる弾数です。
    inline constexpr std::uint32_t RELOAD_DURATION_TICKS = 120; //!< 60Hzで2秒に相当するリロード時間です。
}
