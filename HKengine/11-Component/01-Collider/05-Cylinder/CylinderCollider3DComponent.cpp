#include "CylinderCollider3DComponent.h"

#include <cmath>

/**
 * @brief Cylinderの半径を設定します。
 * @param[in] _radius 設定する半径です。
 */
void CylinderCollider3DComponent::SetRadius(float _radius)
{
    m_radius = std::fabs(_radius);
}

/**
 * @brief Cylinderの半径を取得します。
 * @return 現在の半径です。
 */
float CylinderCollider3DComponent::GetRadius() const
{
    return m_radius;
}

/**
 * @brief Cylinderの半分の高さを設定します。
 * @param[in] _halfHeight 設定する半分の高さです。
 */
void CylinderCollider3DComponent::SetHalfHeight(float _halfHeight)
{
    m_halfHeight = std::fabs(_halfHeight);
}

/**
 * @brief Cylinderの半分の高さを取得します。
 * @return 現在の半分の高さです。
 */
float CylinderCollider3DComponent::GetHalfHeight() const
{
    return m_halfHeight;
}

