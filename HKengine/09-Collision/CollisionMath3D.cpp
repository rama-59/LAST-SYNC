#include "CollisionMath3D.h"

#include <algorithm>
#include <cmath>

namespace CollisionMath3D
{
    /**
     * @brief 中心座標と半径から球の境界情報を作成します。
     * @param[in] _center 球の中心座標です。
     * @param[in] _radius 球の半径です。
     * @return 作成した球の境界情報を返します。
     */
    BoundingSphere3D MakeSphere(const Vector3& _center, float _radius)
    {
        BoundingSphere3D sphere;
        sphere.m_center = _center;
        sphere.m_radius = std::fabs(_radius);
        return sphere;
    }

    /**
     * @brief 中心座標と半径サイズからAABBを作成します。
     * @param[in] _center AABBの中心座標です。
     * @param[in] _halfExtents 各軸の半分のサイズです。
     * @return 作成したAABBを返します。
     */
    BoundingAABB3D MakeAABB(const Vector3& _center, const Vector3& _halfExtents)
    {
        const Vector3 safeHalfExtents{
            std::fabs(_halfExtents.x),
            std::fabs(_halfExtents.y),
            std::fabs(_halfExtents.z)
        };

        BoundingAABB3D aabb;
        aabb.m_min = _center - safeHalfExtents;
        aabb.m_max = _center + safeHalfExtents;
        return aabb;
    }

    /**
     * @brief 球同士が衝突しているかを判定します。
     * @param[in] _a 判定する球です。
     * @param[in] _b 判定する球です。
     * @return 衝突している場合はtrueを返します。
     */
    bool CheckSphereSphere(const BoundingSphere3D& _a, const BoundingSphere3D& _b)
    {
        const Vector3 diff = _a.m_center - _b.m_center;
        const float radius = _a.m_radius + _b.m_radius;
        return diff.LengthSquared() <= radius * radius;
    }

    /**
     * @brief AABB同士が衝突しているかを判定します。
     * @param[in] _a 判定するAABBです。
     * @param[in] _b 判定するAABBです。
     * @return 衝突している場合はtrueを返します。
     */
    bool CheckAABBAABB(const BoundingAABB3D& _a, const BoundingAABB3D& _b)
    {
        return _a.m_max.x >= _b.m_min.x &&
            _a.m_min.x <= _b.m_max.x &&
            _a.m_max.y >= _b.m_min.y &&
            _a.m_min.y <= _b.m_max.y &&
            _a.m_max.z >= _b.m_min.z &&
            _a.m_min.z <= _b.m_max.z;
    }

    /**
     * @brief 点からAABB上の最近接点を求めます。
     * @param[in] _point 判定する点です。
     * @param[in] _aabb 最近接点を求めるAABBです。
     * @return AABB上の最近接点を返します。
     */
    Vector3 ClosestPointAABB(const Vector3& _point, const BoundingAABB3D& _aabb)
    {
        return Vector3{
            std::clamp(_point.x, _aabb.m_min.x, _aabb.m_max.x),
            std::clamp(_point.y, _aabb.m_min.y, _aabb.m_max.y),
            std::clamp(_point.z, _aabb.m_min.z, _aabb.m_max.z)
        };
    }

    /**
     * @brief 点とAABBの距離の2乗を求めます。
     * @param[in] _point 判定する点です。
     * @param[in] _aabb 距離を求めるAABBです。
     * @return 距離の2乗を返します。
     */
    float SqDistancePointAABB(const Vector3& _point, const BoundingAABB3D& _aabb)
    {
        const Vector3 closestPoint = ClosestPointAABB(_point, _aabb);
        const Vector3 diff = _point - closestPoint;
        return diff.LengthSquared();
    }

    /**
     * @brief 球とAABBが衝突しているかを判定します。
     * @param[in] _sphere 判定する球です。
     * @param[in] _aabb 判定するAABBです。
     * @return 衝突している場合はtrueを返します。
     */
    bool CheckSphereAABB(const BoundingSphere3D& _sphere, const BoundingAABB3D& _aabb)
    {
        return SqDistancePointAABB(_sphere.m_center, _aabb) <= _sphere.m_radius * _sphere.m_radius;
    }
}
