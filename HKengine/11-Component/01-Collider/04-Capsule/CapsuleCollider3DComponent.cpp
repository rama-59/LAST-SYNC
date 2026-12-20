#include "CapsuleCollider3DComponent.h"

#include <algorithm>
#include <cmath>

/**
 * @brief Capsuleの半径を設定します。
 * @param[in] _radius 設定する半径です。
 */
void CapsuleCollider3DComponent::SetRadius(float _radius)
{
    m_radius = std::fabs(_radius);
    m_halfHeight = (std::max)(m_halfHeight, m_radius);
}

/**
 * @brief Capsuleの半径を取得します。
 * @return 現在の半径です。
 */
float CapsuleCollider3DComponent::GetRadius() const
{
    return m_radius;
}

/**
 * @brief Capsule全体の半分の高さを設定します。
 * @param[in] _halfHeight 設定する半分の高さです。
 */
void CapsuleCollider3DComponent::SetHalfHeight(float _halfHeight)
{
    m_halfHeight = (std::max)(std::fabs(_halfHeight), m_radius);
}

/**
 * @brief Capsule全体の半分の高さを取得します。
 * @return 現在の半分の高さです。
 */
float CapsuleCollider3DComponent::GetHalfHeight() const
{
    return m_halfHeight;
}

/**
 * @brief Capsule中心線の半分の長さを取得します。
 * @return 半分の高さから半径を除いた長さです。
 */
float CapsuleCollider3DComponent::GetSegmentHalfLength() const
{
    return m_halfHeight - m_radius;
}

