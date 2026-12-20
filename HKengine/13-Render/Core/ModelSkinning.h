#pragma once

#include <cstddef>
#include <algorithm>
#include <cmath>

namespace ModelSkinning
{
    /** @brief GPUへ一度に渡せるボーン行列の上限です。 */
    inline constexpr std::size_t BONE_MAX = 256;

    /** @brief assimpがtick rateを持たない場合に使う1秒あたりのtick数です。 */
    inline constexpr double DEFAULT_TICKS_PER_SECOND = 30.0;

    /** @brief クリップ時刻をループまたは終端へ補正します。 @param[in] _durationSeconds クリップ長です。 @param[in] _timeSeconds 元時刻です。 @param[in] _loop ループする場合はtrueです。 @return 補正後の時刻です。 */
    inline double NormalizeClipTime(double _durationSeconds, double _timeSeconds, bool _loop)
    {
        if (_durationSeconds <= 0.0)
        {
            return 0.0;
        }
        if (!_loop)
        {
            return std::clamp(_timeSeconds, 0.0, _durationSeconds);
        }
        const double normalized = std::fmod(_timeSeconds, _durationSeconds);
        // 負の時刻の剰余を、同じループ内の正の時刻へ戻します。
        if (normalized < 0.0)
        {
            return normalized + _durationSeconds;
        }
        return normalized;
    }
}
