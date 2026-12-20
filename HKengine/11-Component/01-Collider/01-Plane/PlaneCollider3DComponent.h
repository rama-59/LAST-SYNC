#pragma once

#include "11-Component/01-Collider/Collider3DComponent.h"
#include "03-Math/Vector.h"

class PlaneCollider3DComponent : public Collider3DComponent
{
public:
    /**
     * @brief 床や壁として使うため、初期状態を静的Colliderにします。
     */
    PlaneCollider3DComponent();

    /**
     * @brief Planeの法線を設定します。
     * @param[in] _normal 設定する法線です。
     */
    void SetNormal(const Vector3& _normal);

    /**
     * @brief Planeの法線を取得します。
     * @return 現在の法線です。
     */
    const Vector3& GetNormal() const;

    /**
     * @brief 原点からPlaneまでの距離を設定します。
     * @param[in] _distance 設定する距離です。
     */
    void SetDistance(float _distance);

    /**
     * @brief 原点からPlaneまでの距離を取得します。
     * @return 現在の距離です。
     */
    float GetDistance() const;

private:
    Vector3 m_normal = Vector3{ 0.0f, 1.0f, 0.0f };
    float m_distance = 0.0f;
};
