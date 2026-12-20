#include "12-Network/BattleProtocolContract.h"
#include <algorithm>
#include "PlayerBody.h"
#include <cmath>

namespace
{
    PlayerBodyDimensions g_dimensions{}; //!< 現在共有しているCapsule寸法です。
}

// 寸法が当たり判定に使用できるか確認する関数
bool PlayerBody::IsValid(const PlayerBodyDimensions& _dimensions)
{
    if (!std::isfinite(_dimensions.m_radius) || !std::isfinite(_dimensions.m_halfHeight))
    {
        return false;
    }
    if (_dimensions.m_radius < MIN_RADIUS || _dimensions.m_radius > MAX_RADIUS)
    {
        return false;
    }
    if (_dimensions.m_halfHeight < MIN_HALF_HEIGHT || _dimensions.m_halfHeight > MAX_HALF_HEIGHT)
    {
        return false;
    }
    // Capsuleの直線部分が負にならないよう、半分の高さは半径以上にします。
    return _dimensions.m_halfHeight >= _dimensions.m_radius;
}

// 現在共有されている寸法を取得する関数
const PlayerBodyDimensions& PlayerBody::Get()
{
    return g_dimensions;
}

// 共有する寸法を差し替える関数
bool PlayerBody::Set(const PlayerBodyDimensions& _dimensions)
{
    if (!IsValid(_dimensions))
    {
        return false;
    }

    g_dimensions = _dimensions;
    return true;
}

// 共有する寸法を既定値へ戻す関数
void PlayerBody::Reset()
{
    g_dimensions = PlayerBodyDimensions{};
}

// Capsuleの半径を取得する関数
float PlayerBody::GetRadius()
{
    return g_dimensions.m_radius;
}

// Capsule全体の半分の高さを取得する関数
float PlayerBody::GetHalfHeight()
{
    return g_dimensions.m_halfHeight;
}

// Capsule全体の高さを取得する関数
float PlayerBody::GetHeight()
{
    return g_dimensions.m_halfHeight * 2.0f;
}

// Capsule中心を基準に足元を接地させるY補正を取得する関数
float PlayerBody::GetGroundOffset()
{
    return -g_dimensions.m_halfHeight;
}

// Capsule中心から視点と発射原点までのY距離を取得する関数
float PlayerBody::GetViewHeightOffset()
{
    return g_dimensions.m_halfHeight * VIEW_HEIGHT_RATIO;
}

// GoBattleと同じ固定Tickの進行度から描画と判定の両方に使う率を求めます。
float PlayerBody::CrouchWeight(float step)
{
    const float t = std::clamp(step / BattleProtocolContract::CrouchTicks, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 足元を固定した屈伸中の半高です。半径より小さくしません。
float PlayerBody::HalfHeightAtStep(float step)
{
    return std::lerp(GetHalfHeight(), GetHalfHeight(true), CrouchWeight(step));
}

// 足元を固定して縮められるカプセルの半高を計算します。
float PlayerBody::GetHalfHeight(bool _isCrouching)
{
    return _isCrouching
        ? (std::max)(GetRadius(), GetHalfHeight() * static_cast<float>(BattleProtocolContract::CrouchHeightRatio))
        : GetHalfHeight();
}
