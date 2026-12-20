#include "PlaneCollider3DComponent.h"

/**
 * @brief 床や壁として使うため、初期状態を静的Colliderにします。
 */
PlaneCollider3DComponent::PlaneCollider3DComponent()
{
    SetIsStatic(true);
}

/**
 * @brief Planeの法線を設定します。
 * @param[in] _normal 設定する法線です。
 */
void PlaneCollider3DComponent::SetNormal(const Vector3& _normal)
{
    m_normal = _normal;
}

/**
 * @brief Planeの法線を取得します。
 * @return 現在の法線です。
 */
const Vector3& PlaneCollider3DComponent::GetNormal() const
{
    return m_normal;
}

/**
 * @brief 原点からPlaneまでの距離を設定します。
 * @param[in] _distance 設定する距離です。
 */
void PlaneCollider3DComponent::SetDistance(float _distance)
{
    m_distance = _distance;
}

/**
 * @brief 原点からPlaneまでの距離を取得します。
 * @return 現在の距離です。
 */
float PlaneCollider3DComponent::GetDistance() const
{
    return m_distance;
}
