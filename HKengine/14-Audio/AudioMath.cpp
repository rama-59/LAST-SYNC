#include "AudioMath.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
    constexpr float QUARTER_PI = 3.14159265358979323846f * 0.25f;
    constexpr float MIN_PAN_DISTANCE = 0.0001f;
}

float AudioMath::ComputeDistanceGain(float _distance, float _referenceDistance, float _maxDistance)
{
    if (!std::isfinite(_distance) || _referenceDistance <= 0.0f || _maxDistance <= _referenceDistance)
    {
        return 0.0f;
    }
    if (_distance <= _referenceDistance)
    {
        return 1.0f;
    }
    if (_distance >= _maxDistance)
    {
        return 0.0f;
    }

    // 逆数減衰だけでは遠方で無音にならないため、最大距離へ向けた線形フェードを掛けます。
    const float inverseGain = _referenceDistance / _distance;
    const float fade = (_maxDistance - _distance) / (_maxDistance - _referenceDistance);
    return std::clamp(inverseGain * fade, 0.0f, 1.0f);
}

float AudioMath::ComputeStereoPan(
    const Vector3& _listenerPosition,
    float _listenerYawDegrees,
    const Vector3& _sourcePosition)
{
    const float deltaX = _sourcePosition.x - _listenerPosition.x;
    const float deltaZ = _sourcePosition.z - _listenerPosition.z;
    const float horizontalLength = std::sqrt(deltaX * deltaX + deltaZ * deltaZ);
    if (horizontalLength < MIN_PAN_DISTANCE)
    {
        return 0.0f;
    }

    // Yaw 0度で+Z前方のとき、右方向は(cos, 0, -sin)です。
    const float yawRadians = _listenerYawDegrees * DEGREES_TO_RADIANS;
    const float rightX = std::cos(yawRadians);
    const float rightZ = -std::sin(yawRadians);
    const float pan = (deltaX * rightX + deltaZ * rightZ) / horizontalLength;
    return std::clamp(pan, -1.0f, 1.0f);
}

void AudioMath::ComputePanGains(float _pan, float& _leftGain, float& _rightGain)
{
    // 非有限値は左右どちらにも偏らせず、中央として扱います。
    float clampedPan = 0.0f;
    if (std::isfinite(_pan))
    {
        clampedPan = std::clamp(_pan, -1.0f, 1.0f);
    }
    // -1..1を0..π/2へ写し、左右の2乗和を常に1へ保ちます。
    const float angle = (clampedPan + 1.0f) * QUARTER_PI;
    _leftGain = std::cos(angle);
    _rightGain = std::sin(angle);
}

float AudioMath::SliderToGain(float _value)
{
    float clampedValue = 0.0f;
    if (std::isfinite(_value))
    {
        clampedValue = std::clamp(_value, 0.0f, 1.0f);
    }
    return clampedValue * clampedValue;
}
