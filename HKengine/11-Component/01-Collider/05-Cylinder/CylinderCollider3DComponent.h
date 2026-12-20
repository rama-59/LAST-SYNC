#pragma once

#include "11-Component/01-Collider/Collider3DComponent.h"

/**
 * @brief Y軸方向の有限Cylinder形状を持つ3D Colliderです。
 */
class CylinderCollider3DComponent final : public Collider3DComponent
{
public:
    /**
     * @brief Cylinderの半径を設定します。
     * @param[in] _radius 設定する半径です。負数は絶対値へ変換します。
     */
    void SetRadius(float _radius);

    /**
     * @brief Cylinderの半径を取得します。
     * @return 現在の半径です。
     */
    float GetRadius() const;

    /**
     * @brief Cylinderの半分の高さを設定します。
     * @param[in] _halfHeight 設定する半分の高さです。負数は絶対値へ変換します。
     */
    void SetHalfHeight(float _halfHeight);

    /**
     * @brief Cylinderの半分の高さを取得します。
     * @return 現在の半分の高さです。
     */
    float GetHalfHeight() const;

private:
    float m_radius = 0.5f;
    float m_halfHeight = 0.5f;
};

