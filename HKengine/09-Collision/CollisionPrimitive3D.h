#pragma once

#include "03-Math/Vector.h"

/**
 * @brief 3D衝突判定で使う球の境界情報です。
 */
struct BoundingSphere3D
{
    Vector3 m_center = Vector3{ 0.0f, 0.0f, 0.0f }; //!< 球の中心座標です。
    float m_radius = 0.0f; //!< 球の半径です。
};

/**
 * @brief 3D衝突判定で使う軸平行境界ボックスです。
 */
struct BoundingAABB3D
{
    Vector3 m_min = Vector3{ 0.0f, 0.0f, 0.0f }; //!< 最小座標です。
    Vector3 m_max = Vector3{ 0.0f, 0.0f, 0.0f }; //!< 最大座標です。
};

/**
 * @brief 3D衝突判定の結果情報です。
 */
struct CollisionResult3D
{
    bool m_isHit = false; //!< 衝突している場合はtrueです。
    Vector3 m_normal = Vector3{ 0.0f, 0.0f, 0.0f }; //!< 自分側を押し戻す向きの法線です。
    float m_penetration = 0.0f; //!< めり込み量です。
};
