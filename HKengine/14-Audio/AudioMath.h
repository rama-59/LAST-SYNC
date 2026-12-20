#pragma once

#include "03-Math/Vector.h"

/**
 * @brief 音量と定位を求める純粋関数群です。
 * @note デバイスに依存しないため単体テストの対象にします。
 */
namespace AudioMath
{
    /**
     * @brief 距離による音量の減衰率を求めます。
     * @param[in] _distance 聴取者から音源までの距離です。
     * @param[in] _referenceDistance この距離までは減衰させない距離です。
     * @param[in] _maxDistance この距離で無音になる距離です。
     * @return 0～1の音量倍率です。
     * @note referenceDistance以降は逆数減衰し、maxDistanceへ向けて線形に0へ寄せます。
     */
    float ComputeDistanceGain(float _distance, float _referenceDistance, float _maxDistance);

    /**
     * @brief 聴取者の水平向きから見た音源の左右位置を求めます。
     * @param[in] _listenerPosition 聴取者の位置です。
     * @param[in] _listenerYawDegrees 聴取者の水平向きです。0度で+Z、90度で+Xを向きます。
     * @param[in] _sourcePosition 音源の位置です。
     * @return -1(左)～1(右)のパンです。重なっている場合は0です。
     */
    float ComputeStereoPan(
        const Vector3& _listenerPosition,
        float _listenerYawDegrees,
        const Vector3& _sourcePosition);

    /**
     * @brief 等パワーのパンから左右チャンネルの音量を求めます。
     * @param[in] _pan -1(左)～1(右)のパンです。範囲外は丸めます。
     * @param[out] _leftGain 左チャンネルの音量です。
     * @param[out] _rightGain 右チャンネルの音量です。
     */
    void ComputePanGains(float _pan, float& _leftGain, float& _rightGain);

    /**
     * @brief 音量スライダーの値を再生時の音量倍率へ変換します。
     * @param[in] _value 0～1の線形値です。範囲外は丸めます。
     * @return 知覚上の均等さを考慮して2乗した音量倍率です。
     */
    float SliderToGain(float _value);
}
