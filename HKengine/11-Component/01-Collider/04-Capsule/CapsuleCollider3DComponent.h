#pragma once

#include "11-Component/01-Collider/Collider3DComponent.h"

/**
 * @brief Y軸方向のCapsule形状を持つ3D Colliderです。
 */
class CapsuleCollider3DComponent final : public Collider3DComponent
{
public:
    /**
     * @brief Capsuleの半径を設定します。
     * @param[in] _radius 設定する半径です。負数は絶対値へ変換します。
     */
    void SetRadius(float _radius);

    /**
     * @brief Capsuleの半径を取得します。
     * @return 現在の半径です。
     */
    float GetRadius() const;

    /**
     * @brief Capsule全体の半分の高さを設定します。
     * @param[in] _halfHeight 設定する半分の高さです。半径未満の場合は半径へ補正します。
     */
    void SetHalfHeight(float _halfHeight);

    /**
     * @brief Capsule全体の半分の高さを取得します。
     * @return 現在の半分の高さです。
     */
    float GetHalfHeight() const;

    /**
     * @brief Capsule中心線の半分の長さを取得します。
     * @return 半分の高さから半径を除いた長さです。
     */
    float GetSegmentHalfLength() const;

private:
    float m_radius = 0.5f;
    float m_halfHeight = 1.0f;
};

