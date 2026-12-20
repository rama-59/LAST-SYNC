#pragma once

#include <cstdint>
#include "12-Network/BattleProtocolContract.h"

/**
 * @brief サーバーとクライアントで共有する試合進行設定です。
 */
namespace MatchTuning
{
    inline constexpr std::uint32_t DURATION_TICKS = BattleProtocolContract::MatchDurationTicks; //!< 60Hzで5分に相当する試合時間です。
    inline constexpr std::uint32_t START_COUNTDOWN_MILLISECONDS = 10000U;

    // 未開始Snapshotの残り時間を開始予告として扱う。旧サーバーの5分表示値は対象外にする。
    inline bool IsStartCountdown(bool _isMatchStarted, bool _isMatchEnded, std::uint32_t _remainingMilliseconds)
    {
        if (_isMatchStarted)
        {
            return false;
        }
        if (_isMatchEnded)
        {
            return false;
        }
        if (_remainingMilliseconds == 0)
        {
            return false;
        }
        return _remainingMilliseconds <= START_COUNTDOWN_MILLISECONDS;
    }
}
