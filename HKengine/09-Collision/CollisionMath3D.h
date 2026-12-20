#pragma once

#include "09-Collision/CollisionPrimitive3D.h"

/**
 * @brief 3D衝突判定の数学的計算を行う名前空間です。
 */
namespace CollisionMath3D
{
    /**
     * @brief 中心座標と半径から球の境界情報を作成します。
     * @param[in] _center 球の中心座標です。
     * @param[in] _radius 球の半径です。
     * @return 作成した球の境界情報を返します。
     */
    BoundingSphere3D MakeSphere(const Vector3& _center, float _radius);

    /**
     * @brief 中心座標と半径サイズからAABBを作成します。
     * @param[in] _center AABBの中心座標です。
     * @param[in] _halfExtents 各軸の半分のサイズです。
     * @return 作成したAABBを返します。
     */
    BoundingAABB3D MakeAABB(const Vector3& _center, const Vector3& _halfExtents);

    /**
     * @brief 球同士が衝突しているかを判定します。
     * @param[in] _a 判定する球です。
     * @param[in] _b 判定する球です。
     * @return 衝突している場合はtrueを返します。
     */
    bool CheckSphereSphere(const BoundingSphere3D& _a, const BoundingSphere3D& _b);

    /**
     * @brief AABB同士が衝突しているかを判定します。
     * @param[in] _a 判定するAABBです。
     * @param[in] _b 判定するAABBです。
     * @return 衝突している場合はtrueを返します。
     */
    bool CheckAABBAABB(const BoundingAABB3D& _a, const BoundingAABB3D& _b);

    /**
     * @brief 点からAABB上の最近接点を求めます。
     * @param[in] _point 判定する点です。
     * @param[in] _aabb 最近接点を求めるAABBです。
     * @return AABB上の最近接点を返します。
     */
    Vector3 ClosestPointAABB(const Vector3& _point, const BoundingAABB3D& _aabb);

    /**
     * @brief 点とAABBの距離の2乗を求めます。
     * @param[in] _point 判定する点です。
     * @param[in] _aabb 距離を求めるAABBです。
     * @return 距離の2乗を返します。
     */
    float SqDistancePointAABB(const Vector3& _point, const BoundingAABB3D& _aabb);

    /**
     * @brief 球とAABBが衝突しているかを判定します。
     * @param[in] _sphere 判定する球です。
     * @param[in] _aabb 判定するAABBです。
     * @return 衝突している場合はtrueを返します。
     */
    bool CheckSphereAABB(const BoundingSphere3D& _sphere, const BoundingAABB3D& _aabb);
}
