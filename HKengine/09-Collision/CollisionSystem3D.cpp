#include "CollisionSystem3D.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "06-World/GameObject.h"
#include "09-Collision/CollisionMath3D.h"
#include "09-Collision/CollisionShape3D.h"
#include "11-Component/01-Collider/Collider3DComponent.h"
#include "11-Component/01-Collider/01-Plane/PlaneCollider3DComponent.h"
#include "11-Component/01-Collider/02-Cube/CubeCollider3DComponent.h"
#include "11-Component/01-Collider/03-Sphere/SphereCollider3DComponent.h"
#include "11-Component/01-Collider/04-Capsule/CapsuleCollider3DComponent.h"
#include "11-Component/01-Collider/05-Cylinder/CylinderCollider3DComponent.h"

namespace
{
    /**
     * @brief 回転Cubeを内包するワールドAABBを求めます。
     * @param[in] _cube 判定するCube Colliderです。
     * @return 回転を反映したワールドAABBを返します。
     */
    BoundingAABB3D GetCubeWorldAabb(const CubeCollider3DComponent& _cube)
    {
        const Transform& transform = _cube.GetOwner()->GetTransform();
        const Vector3 halfExtents = _cube.GetHalfExtents();
        const Vector3 axisX = Vector3::Transform(Vector3{ halfExtents.x, 0.0f, 0.0f }, transform.m_rotation);
        const Vector3 axisY = Vector3::Transform(Vector3{ 0.0f, halfExtents.y, 0.0f }, transform.m_rotation);
        const Vector3 axisZ = Vector3::Transform(Vector3{ 0.0f, 0.0f, halfExtents.z }, transform.m_rotation);
        const Vector3 worldHalfExtents{
            std::fabs(axisX.x) + std::fabs(axisY.x) + std::fabs(axisZ.x),
            std::fabs(axisX.y) + std::fabs(axisY.y) + std::fabs(axisZ.y),
            std::fabs(axisX.z) + std::fabs(axisY.z) + std::fabs(axisZ.z)
        };
        return CollisionMath3D::MakeAABB(transform.m_position, worldHalfExtents);
    }

    /**
     * @brief Cubeの局所座標と局所方向を取得します。
     * @param[in] _cube 基準にするCube Colliderです。
     * @param[in] _worldPoint ワールド座標です。
     * @param[in] _worldDirection ワールド方向です。
     * @param[out] _localPoint Cube基準の局所座標です。
     * @param[out] _localDirection Cube基準の局所方向です。
     */
    void ToCubeLocal(
        const CubeCollider3DComponent& _cube,
        const Vector3& _worldPoint,
        const Vector3& _worldDirection,
        Vector3& _localPoint,
        Vector3& _localDirection)
    {
        const Transform& transform = _cube.GetOwner()->GetTransform();
        Quaternion inverseRotation;
        transform.m_rotation.Inverse(inverseRotation);
        _localPoint = Vector3::Transform(_worldPoint - transform.m_position, inverseRotation);
        _localDirection = Vector3::Transform(_worldDirection, inverseRotation);
    }
}

/** @brief 全レイヤー間の衝突を有効にして衝突システムを生成します。 */
CollisionSystem3D::CollisionSystem3D()
{
	// すべてのレイヤー同士の衝突判定を初期化(有効化)
    for (std::size_t row = 0; row < static_cast<std::size_t>(COLLISION_LAYER::COUNT); ++row)
    {
        for (std::size_t column = 0; column < static_cast<std::size_t>(COLLISION_LAYER::COUNT); ++column)
        {
            m_layerMatrix[row][column] = true;
        }
    }
}

void CollisionSystem3D::Register(Collider3DComponent* _collider)
{
    if (_collider == nullptr)
    {
        return;
    }

    if (std::find(m_colliders.begin(), m_colliders.end(), _collider) != m_colliders.end())
    {
        return;
    }

    m_colliders.emplace_back(_collider);
}

void CollisionSystem3D::Unregister(Collider3DComponent* _collider)
{
    m_colliders.erase(
        std::remove(m_colliders.begin(), m_colliders.end(), _collider),
        m_colliders.end()
    );
}

void CollisionSystem3D::UnregisterByOwner(GameObject* _owner)
{
    m_colliders.erase(
        std::remove_if(
            m_colliders.begin(),
            m_colliders.end(),
            [_owner](const Collider3DComponent* _collider)
            {
                return _collider == nullptr || _collider->GetOwner() == _owner;
            }
        ),
        m_colliders.end()
    );
}

void CollisionSystem3D::SetLayerCollision(COLLISION_LAYER _a, COLLISION_LAYER _b, bool _enabled)
{
    const std::size_t row = static_cast<std::size_t>(_a);
    const std::size_t column = static_cast<std::size_t>(_b);

    if (row >= static_cast<std::size_t>(COLLISION_LAYER::COUNT) ||
        column >= static_cast<std::size_t>(COLLISION_LAYER::COUNT))
    {
        return;
    }

    m_layerMatrix[row][column] = _enabled;
    m_layerMatrix[column][row] = _enabled;
}

bool CollisionSystem3D::ShouldCollide(COLLISION_LAYER _a, COLLISION_LAYER _b) const
{
    const std::size_t row = static_cast<std::size_t>(_a);
    const std::size_t column = static_cast<std::size_t>(_b);

    if (row >= static_cast<std::size_t>(COLLISION_LAYER::COUNT) ||
        column >= static_cast<std::size_t>(COLLISION_LAYER::COUNT))
    {
        return false;
    }

    return m_layerMatrix[row][column];
}

/**
 * @brief 指定Rayと衝突可能なColliderのうち最も近い命中を取得する関数です。
 * @param[in] _origin Rayのワールド原点です。
 * @param[in] _direction Rayの進行方向です。
 * @param[in] _maxDistance 判定する最大距離です。
 * @param[in] _queryLayer Rayが属するCollisionLayerです。
 * @param[in] _ignoredOwner 判定から除外するGameObjectです。
 * @param[in] _secondaryIgnoredOwner 追加で除外するGameObjectです。
 * @param[in] _sweepRadius Rayを球として掃引する半径です。
 * @return 最も近い命中情報です。
 */
RaycastHit3D CollisionSystem3D::Raycast(
    const Vector3& _origin,
    const Vector3& _direction,
    float _maxDistance,
    COLLISION_LAYER _queryLayer,
    const GameObject* _ignoredOwner,
    const GameObject* _secondaryIgnoredOwner,
    float _sweepRadius) const
{
    RaycastHit3D closestHit;
    if (!std::isfinite(_origin.x)
        || !std::isfinite(_origin.y)
        || !std::isfinite(_origin.z)
        || !std::isfinite(_direction.x)
        || !std::isfinite(_direction.y)
        || !std::isfinite(_direction.z)
        || !std::isfinite(_maxDistance)
        || !std::isfinite(_sweepRadius)
        || _maxDistance < 0.0f
        || _sweepRadius < 0.0f
        || _direction.LengthSquared() <= 0.0f
        || static_cast<std::size_t>(_queryLayer)
            >= static_cast<std::size_t>(COLLISION_LAYER::COUNT))
    {
        return closestHit;
    }

    Vector3 normalizedDirection = _direction;
    normalizedDirection.Normalize();
    float closestDistance = _maxDistance;

    for (Collider3DComponent* collider : m_colliders)
    {
        if (collider == nullptr
            || !collider->IsEnabled()
            || !ShouldCollide(_queryLayer, collider->GetCollisionLayer()))
        {
            continue;
        }

        GameObject* owner = collider->GetOwner();
        if (owner == nullptr
            || owner == _ignoredOwner
            || owner == _secondaryIgnoredOwner
            || owner->IsDestroyRequested())
        {
            continue;
        }

        float distance = 0.0f;
        Vector3 normal;
        if (!IntersectRayCollider(
                collider,
                _origin,
                normalizedDirection,
                closestDistance,
                _sweepRadius,
                distance,
                normal))
        {
            continue;
        }
        if (closestHit.m_isHit && distance >= closestDistance)
        {
            continue;
        }

        closestDistance = distance;
        closestHit.m_isHit = true;
        closestHit.m_distance = distance;
        closestHit.m_point = _origin + normalizedDirection * distance;
        closestHit.m_normal = normal;
        closestHit.m_collider = collider;
    }

    return closestHit;
}

void CollisionSystem3D::FixedUpdate()
{
    m_colliders.erase(
        std::remove(m_colliders.begin(), m_colliders.end(), nullptr),
        m_colliders.end()
    );

    const std::size_t colliderCount = m_colliders.size();
    m_lastBroadPhasePairCount = 0;
    m_lastNarrowPhasePairCount = 0;

    // 第1フェーズでは有効な組み合わせをAABBで絞り込み、第2フェーズだけ形状別の精密判定を行います。
    // ペア列挙自体はO(n^2)のため、大規模化するときは空間グリッドやBVHへの置き換えが必要です。
    for (std::size_t left = 0; left < colliderCount; ++left)
    {
        Collider3DComponent* a = m_colliders[left];

        if (a == nullptr || !a->IsEnabled() || a->IsQueryOnly())
        {
            continue;
        }

        GameObject* ownerA = a->GetOwner();

        if (ownerA == nullptr || ownerA->IsDestroyRequested())
        {
            continue;
        }

        for (std::size_t right = left + 1; right < colliderCount; ++right)
        {
            Collider3DComponent* b = m_colliders[right];

            if (b == nullptr || !b->IsEnabled() || b->IsQueryOnly())
            {
                continue;
            }

            GameObject* ownerB = b->GetOwner();

            if (ownerB == nullptr || ownerB->IsDestroyRequested() || ownerA == ownerB)
            {
                continue;
            }

            if (!ShouldCollide(a->GetCollisionLayer(), b->GetCollisionLayer()))
            {
                continue;
            }

            ++m_lastBroadPhasePairCount;

            if (!IsBroadPhaseCandidate(a, b))
            {
                continue;
            }

            ++m_lastNarrowPhasePairCount;
            const CollisionResult3D result = CheckCollision(a, b);

            if (!result.m_isHit)
            {
                continue;
            }

            ownerA->NotifyCollision(a, b, result);
            ownerB->NotifyCollision(b, a, MakeReversedResult(result));

            ResolveCollision(a, b, result);
        }
    }
}

/**
 * @brief 直前の固定更新で広域判定を行ったColliderペア数を取得します。
 * @return 広域判定へ渡したペア数です。
 */
std::size_t CollisionSystem3D::GetLastBroadPhasePairCount() const
{
    return m_lastBroadPhasePairCount;
}

/**
 * @brief 直前の固定更新で精密判定を行ったColliderペア数を取得します。
 * @return 精密判定へ渡したペア数です。
 */
std::size_t CollisionSystem3D::GetLastNarrowPhasePairCount() const
{
    return m_lastNarrowPhasePairCount;
}

/**
 * @brief Rayと1つの対応Colliderの命中距離と法線を求める関数です。
 * @param[in] _collider 判定するColliderです。
 * @param[in] _origin Rayのワールド原点です。
 * @param[in] _direction 正規化済みRay方向です。
 * @param[in] _maxDistance 判定する最大距離です。
 * @param[in] _sweepRadius Rayを球として掃引する半径です。
 * @param[out] _distance Ray原点から命中点までの距離です。
 * @param[out] _normal 命中面からRay側を向く法線です。
 * @return 対応形状へ命中した場合はtrueです。
 */
bool CollisionSystem3D::IntersectRayCollider(
    const Collider3DComponent* _collider,
    const Vector3& _origin,
    const Vector3& _direction,
    float _maxDistance,
    float _sweepRadius,
    float& _distance,
    Vector3& _normal)
{
    if (_collider == nullptr || _collider->GetOwner() == nullptr)
    {
        return false;
    }

    if (const auto* cube = dynamic_cast<const CubeCollider3DComponent*>(_collider))
    {
        const Transform& transform = cube->GetOwner()->GetTransform();
        Vector3 localOrigin;
        Vector3 localDirection;
        ToCubeLocal(*cube, _origin, _direction, localOrigin, localDirection);
        const BoundingAABB3D bounds = CollisionMath3D::MakeAABB(
            Vector3{},
            cube->GetHalfExtents() + Vector3{ _sweepRadius, _sweepRadius, _sweepRadius });
        Vector3 localNormal;
        if (!IntersectRayAabb(
            localOrigin,
            localDirection,
            bounds,
            _maxDistance,
            _distance,
            localNormal))
        {
            return false;
        }

        _normal = Vector3::Transform(localNormal, transform.m_rotation);
        _normal.Normalize();
        return true;
    }

    if (const auto* sphere = dynamic_cast<const SphereCollider3DComponent*>(_collider))
    {
        return IntersectRaySphere(
            _origin,
            _direction,
            *sphere,
            _maxDistance,
            _sweepRadius,
            _distance,
            _normal);
    }

    if (const auto* capsule = dynamic_cast<const CapsuleCollider3DComponent*>(_collider))
    {
        return IntersectRayCapsule(
            _origin, _direction, *capsule, _maxDistance, _sweepRadius, _distance, _normal);
    }

    if (const auto* cylinder = dynamic_cast<const CylinderCollider3DComponent*>(_collider))
    {
        return IntersectRayCylinder(
            _origin, _direction, *cylinder, _maxDistance, _sweepRadius, _distance, _normal);
    }

    if (const auto* plane = dynamic_cast<const PlaneCollider3DComponent*>(_collider))
    {
        return IntersectRayPlane(
            _origin,
            _direction,
            *plane,
            _maxDistance,
            _sweepRadius,
            _distance,
            _normal);
    }

    return false;
}

/**
 * @brief Rayと軸平行境界ボックスの交差を判定する関数です。
 * @param[in] _origin Rayのワールド原点です。
 * @param[in] _direction 正規化済みRay方向です。
 * @param[in] _bounds 判定するAABBです。
 * @param[in] _maxDistance 判定する最大距離です。
 * @param[out] _distance Ray原点から命中点までの距離です。
 * @param[out] _normal 命中面からRay側を向く法線です。
 * @return 命中した場合はtrueです。
 */
bool CollisionSystem3D::IntersectRayAabb(
    const Vector3& _origin,
    const Vector3& _direction,
    const BoundingAABB3D& _bounds,
    float _maxDistance,
    float& _distance,
    Vector3& _normal)
{
    constexpr float DIRECTION_EPSILON = 0.000001f;
    float minimumDistance = 0.0f;
    float maximumDistance = _maxDistance;
    Vector3 entryNormal = -_direction;

    const auto updateSlab = [&minimumDistance, &maximumDistance, &entryNormal](
        float _rayOrigin,
        float _rayDirection,
        float _minimum,
        float _maximum,
        const Vector3& _minimumNormal,
        const Vector3& _maximumNormal)
    {
        if (std::fabs(_rayDirection) <= DIRECTION_EPSILON)
        {
            return _rayOrigin >= _minimum && _rayOrigin <= _maximum;
        }

        const float inverseDirection = 1.0f / _rayDirection;
        float entryDistance = (_minimum - _rayOrigin) * inverseDirection;
        float exitDistance = (_maximum - _rayOrigin) * inverseDirection;
        Vector3 slabEntryNormal = _minimumNormal;
        if (entryDistance > exitDistance)
        {
            std::swap(entryDistance, exitDistance);
            slabEntryNormal = _maximumNormal;
        }

        if (entryDistance > minimumDistance)
        {
            minimumDistance = entryDistance;
            entryNormal = slabEntryNormal;
        }
        maximumDistance = (std::min)(maximumDistance, exitDistance);
        return minimumDistance <= maximumDistance;
    };

    if (!updateSlab(
            _origin.x,
            _direction.x,
            _bounds.m_min.x,
            _bounds.m_max.x,
            Vector3{ -1.0f, 0.0f, 0.0f },
            Vector3{ 1.0f, 0.0f, 0.0f }))
    {
        return false;
    }
    if (!updateSlab(
            _origin.y,
            _direction.y,
            _bounds.m_min.y,
            _bounds.m_max.y,
            Vector3{ 0.0f, -1.0f, 0.0f },
            Vector3{ 0.0f, 1.0f, 0.0f }))
    {
        return false;
    }
    if (!updateSlab(
            _origin.z,
            _direction.z,
            _bounds.m_min.z,
            _bounds.m_max.z,
            Vector3{ 0.0f, 0.0f, -1.0f },
            Vector3{ 0.0f, 0.0f, 1.0f }))
    {
        return false;
    }

    _distance = minimumDistance;
    _normal = entryNormal;
    return _distance <= _maxDistance;
}

/**
 * @brief RayとSphere Colliderの交差を判定する関数です。
 * @param[in] _origin Rayのワールド原点です。
 * @param[in] _direction 正規化済みRay方向です。
 * @param[in] _sphere 判定するSphere Colliderです。
 * @param[in] _maxDistance 判定する最大距離です。
 * @param[in] _sweepRadius Rayを球として掃引する半径です。
 * @param[out] _distance Ray原点から命中点までの距離です。
 * @param[out] _normal 命中面からRay側を向く法線です。
 * @return 命中した場合はtrueです。
 */
bool CollisionSystem3D::IntersectRaySphere(
    const Vector3& _origin,
    const Vector3& _direction,
    const SphereCollider3DComponent& _sphere,
    float _maxDistance,
    float _sweepRadius,
    float& _distance,
    Vector3& _normal)
{
    const Vector3 center = _sphere.GetOwner()->GetTransform().m_position;
    const float radius = std::fabs(_sphere.GetRadius()) + _sweepRadius;
    if (radius <= 0.0f)
    {
        return false;
    }

    const Vector3 centerToOrigin = _origin - center;
    const float originDistanceSquared = centerToOrigin.LengthSquared();
    if (originDistanceSquared <= radius * radius)
    {
        _distance = 0.0f;
        _normal = -_direction;
        return true;
    }

    const float projection = centerToOrigin.Dot(_direction);
    const float discriminant = projection * projection
        - (originDistanceSquared - radius * radius);
    if (discriminant < 0.0f)
    {
        return false;
    }

    const float hitDistance = -projection - std::sqrt(discriminant);
    if (hitDistance < 0.0f || hitDistance > _maxDistance)
    {
        return false;
    }

    _distance = hitDistance;
    _normal = _origin + _direction * _distance - center;
    _normal.Normalize();
    return true;
}

/**
 * @brief RayとPlane Colliderの交差を判定する関数です。
 * @param[in] _origin Rayのワールド原点です。
 * @param[in] _direction 正規化済みRay方向です。
 * @param[in] _plane 判定するPlane Colliderです。
 * @param[in] _maxDistance 判定する最大距離です。
 * @param[in] _sweepRadius Rayを球として掃引する半径です。
 * @param[out] _distance Ray原点から命中点までの距離です。
 * @param[out] _normal 命中面からRay側を向く法線です。
 * @return 命中した場合はtrueです。
 */
bool CollisionSystem3D::IntersectRayPlane(
    const Vector3& _origin,
    const Vector3& _direction,
    const PlaneCollider3DComponent& _plane,
    float _maxDistance,
    float _sweepRadius,
    float& _distance,
    Vector3& _normal)
{
    constexpr float PARALLEL_EPSILON = 0.000001f;
    Vector3 planeNormal = _plane.GetNormal();
    if (planeNormal.LengthSquared() <= 0.0f)
    {
        return false;
    }
    planeNormal.Normalize();

    const float signedOriginDistance = _origin.Dot(planeNormal) - _plane.GetDistance();
    if (std::fabs(signedOriginDistance) <= _sweepRadius)
    {
        _distance = 0.0f;
        if (signedOriginDistance >= 0.0f)
        {
            _normal = planeNormal;
        }
        else
        {
            _normal = -planeNormal;
        }
        return true;
    }

    const float denominator = _direction.Dot(planeNormal);
    if (std::fabs(denominator) <= PARALLEL_EPSILON)
    {
        return false;
    }

    // 平面のどちら側から近づくかに合わせて、球の接触位置を選びます。
    float targetDistance = -_sweepRadius;
    if (signedOriginDistance > 0.0f)
    {
        targetDistance = _sweepRadius;
    }
    const float hitDistance = (targetDistance - signedOriginDistance) / denominator;
    if (hitDistance < 0.0f || hitDistance > _maxDistance)
    {
        return false;
    }

    _distance = hitDistance;
    if (denominator < 0.0f)
    {
        _normal = planeNormal;
    }
    else
    {
        _normal = -planeNormal;
    }
    return true;
}

/**
 * @brief RayとY軸Capsuleの交差を判定する関数です。
 * @param[in] _origin Rayのワールド原点です。
 * @param[in] _direction 正規化済みRay方向です。
 * @param[in] _capsule 判定するCapsule Colliderです。
 * @param[in] _maxDistance 判定する最大距離です。
 * @param[in] _sweepRadius Rayを球として掃引する半径です。
 * @param[out] _distance Ray原点から命中点までの距離です。
 * @param[out] _normal 命中面からRay側を向く法線です。
 * @return 命中した場合はtrueです。
 */
bool CollisionSystem3D::IntersectRayCapsule(
    const Vector3& _origin,
    const Vector3& _direction,
    const CapsuleCollider3DComponent& _capsule,
    float _maxDistance,
    float _sweepRadius,
    float& _distance,
    Vector3& _normal)
{
    const Vector3 center = _capsule.GetOwner()->GetTransform().m_position;
    const float radius = _capsule.GetRadius() + _sweepRadius;
    const float halfSegment = _capsule.GetSegmentHalfLength();
    const Vector3 localOrigin = _origin - center;
    const float radialSquared = localOrigin.x * localOrigin.x + localOrigin.z * localOrigin.z;
    if (radialSquared <= radius * radius && std::fabs(localOrigin.y) <= halfSegment)
    {
        _distance = 0.0f;
        _normal = -_direction;
        return true;
    }
    for (const float capY : { -halfSegment, halfSegment })
    {
        if ((localOrigin - Vector3{ 0.0f, capY, 0.0f }).LengthSquared() <= radius * radius)
        {
            _distance = 0.0f;
            _normal = -_direction;
            return true;
        }
    }

    bool isHit = false;
    float closestDistance = _maxDistance;
    Vector3 closestNormal{};
    const auto consider = [&isHit, &closestDistance, &closestNormal, _maxDistance](float _candidateDistance, const Vector3& _candidateNormal)
    {
        if (_candidateDistance >= 0.0f && _candidateDistance <= _maxDistance && (!isHit || _candidateDistance < closestDistance))
        {
            isHit = true;
            closestDistance = _candidateDistance;
            closestNormal = _candidateNormal;
        }
    };

    const float quadraticA = _direction.x * _direction.x + _direction.z * _direction.z;
    const float quadraticB = 2.0f * (localOrigin.x * _direction.x + localOrigin.z * _direction.z);
    const float quadraticC = radialSquared - radius * radius;
    if (quadraticA > 0.000001f)
    {
        const float discriminant = quadraticB * quadraticB - 4.0f * quadraticA * quadraticC;
        if (discriminant >= 0.0f)
        {
            const float squareRoot = std::sqrt(discriminant);
            for (const float candidateDistance : { (-quadraticB - squareRoot) / (2.0f * quadraticA), (-quadraticB + squareRoot) / (2.0f * quadraticA) })
            {
                const Vector3 point = localOrigin + _direction * candidateDistance;
                if (std::fabs(point.y) <= halfSegment)
                {
                    Vector3 candidateNormal{ point.x, 0.0f, point.z };
                    candidateNormal.Normalize();
                    consider(candidateDistance, candidateNormal);
                }
            }
        }
    }

    for (const float capY : { -halfSegment, halfSegment })
    {
        const Vector3 capCenter{ 0.0f, capY, 0.0f };
        const Vector3 toOrigin = localOrigin - capCenter;
        const float projection = toOrigin.Dot(_direction);
        const float discriminant = projection * projection - (toOrigin.LengthSquared() - radius * radius);
        if (discriminant >= 0.0f)
        {
            const float candidateDistance = -projection - std::sqrt(discriminant);
            const Vector3 point = localOrigin + _direction * candidateDistance;
            Vector3 candidateNormal = point - capCenter;
            if (candidateNormal.LengthSquared() > 0.0f)
            {
                candidateNormal.Normalize();
                consider(candidateDistance, candidateNormal);
            }
        }
    }

    if (!isHit)
    {
        return false;
    }
    _distance = closestDistance;
    _normal = closestNormal;
    return true;
}

/**
 * @brief RayとY軸Cylinderの交差を判定する関数です。
 * @param[in] _origin Rayのワールド原点です。
 * @param[in] _direction 正規化済みRay方向です。
 * @param[in] _cylinder 判定するCylinder Colliderです。
 * @param[in] _maxDistance 判定する最大距離です。
 * @param[in] _sweepRadius Rayを球として掃引する半径です。
 * @param[out] _distance Ray原点から命中点までの距離です。
 * @param[out] _normal 命中面からRay側を向く法線です。
 * @return 命中した場合はtrueです。
 */
bool CollisionSystem3D::IntersectRayCylinder(
    const Vector3& _origin,
    const Vector3& _direction,
    const CylinderCollider3DComponent& _cylinder,
    float _maxDistance,
    float _sweepRadius,
    float& _distance,
    Vector3& _normal)
{
    const Vector3 center = _cylinder.GetOwner()->GetTransform().m_position;
    const Vector3 localOrigin = _origin - center;
    if (_sweepRadius > 0.000001f)
    {
        const float radius = _cylinder.GetRadius();
        const float halfHeight = _cylinder.GetHalfHeight();
        const float tolerance = 0.00001f * (std::max)(1.0f, (std::max)((std::max)(radius, halfHeight), _sweepRadius));
        const float radialDirectionSquared = _direction.x * _direction.x + _direction.z * _direction.z;
        if (radialDirectionSquared > tolerance * tolerance)
        {
            const float closestDistance = -(
                localOrigin.x * _direction.x + localOrigin.z * _direction.z) / radialDirectionSquared;
            if (closestDistance >= 0.0f && closestDistance <= _maxDistance)
            {
                const Vector3 closestPoint = localOrigin + _direction * closestDistance;
                const float closestRadialDistance = std::sqrt(
                    closestPoint.x * closestPoint.x + closestPoint.z * closestPoint.z);
                if (std::fabs(closestPoint.y) <= halfHeight
                    && std::fabs(closestRadialDistance - (radius + _sweepRadius)) <= tolerance)
                {
                    _distance = closestDistance;
                    _normal = Vector3{ closestPoint.x / closestRadialDistance, 0.0f, closestPoint.z / closestRadialDistance };
                    return true;
                }
            }
        }
        const auto signedDistanceAt = [&localOrigin, &_direction, radius, halfHeight](float _queryDistance)
        {
            const Vector3 point = localOrigin + _direction * _queryDistance;
            const float radialLength = std::sqrt(point.x * point.x + point.z * point.z);
            const float radialOffset = radialLength - radius;
            const float verticalOffset = std::fabs(point.y) - halfHeight;
            const float outsideRadial = (std::max)(radialOffset, 0.0f);
            const float outsideVertical = (std::max)(verticalOffset, 0.0f);
            return (std::min)((std::max)(radialOffset, verticalOffset), 0.0f)
                + std::sqrt(outsideRadial * outsideRadial + outsideVertical * outsideVertical);
        };
        const auto normalAt = [&localOrigin, &_direction, radius, halfHeight](float _queryDistance)
        {
            const Vector3 point = localOrigin + _direction * _queryDistance;
            const float radialLength = std::sqrt(point.x * point.x + point.z * point.z);
            const float radialOffset = radialLength - radius;
            const float verticalOffset = std::fabs(point.y) - halfHeight;
            const float outsideRadial = (std::max)(radialOffset, 0.0f);
            const float outsideVertical = (std::max)(verticalOffset, 0.0f);
            if (outsideRadial > 0.0f && outsideVertical > 0.0f)
            {
                float verticalNormal = -outsideVertical;
                if (point.y >= 0.0f)
                {
                    verticalNormal = outsideVertical;
                }
                Vector3 normal{
                    point.x / radialLength * outsideRadial,
                    verticalNormal,
                    point.z / radialLength * outsideRadial };
                normal.Normalize();
                return normal;
            }
            if (radialOffset > verticalOffset && radialLength > 0.0f)
            {
                return Vector3{ point.x / radialLength, 0.0f, point.z / radialLength };
            }
            if (point.y >= 0.0f)
            {
                return Vector3{ 0.0f, 1.0f, 0.0f };
            }
            return Vector3{ 0.0f, -1.0f, 0.0f };
        };
        if (signedDistanceAt(0.0f) <= _sweepRadius + tolerance)
        {
            _distance = 0.0f;
            _normal = -_direction;
            return true;
        }
        float minimumStart = 0.0f;
        float minimumEnd = _maxDistance;
        for (int iteration = 0; iteration < 64; ++iteration)
        {
            const float left = (minimumStart * 2.0f + minimumEnd) / 3.0f;
            const float right = (minimumStart + minimumEnd * 2.0f) / 3.0f;
            if (signedDistanceAt(left) <= signedDistanceAt(right))
            {
                minimumEnd = right;
            }
            else
            {
                minimumStart = left;
            }
        }
        const float minimumDistance = (minimumStart + minimumEnd) * 0.5f;
        const float minimumGap = signedDistanceAt(minimumDistance) - _sweepRadius;
        // 最も近づく位置でも離れている場合は、交差位置の探索を行いません。
        if (minimumGap > tolerance)
        {
            return false;
        }
        if (std::fabs(minimumGap) <= tolerance)
        {
            _distance = minimumDistance;
            _normal = normalAt(_distance);
            return true;
        }
        float entryStart = 0.0f;
        float entryEnd = minimumDistance;
        for (int iteration = 0; iteration < 64; ++iteration)
        {
            const float middle = (entryStart + entryEnd) * 0.5f;
            if (signedDistanceAt(middle) > _sweepRadius)
            {
                entryStart = middle;
            }
            else
            {
                entryEnd = middle;
            }
        }
        _distance = entryEnd;
        _normal = normalAt(_distance);
        return true;
    }
    const float radius = _cylinder.GetRadius() + _sweepRadius;
    const float halfHeight = _cylinder.GetHalfHeight() + _sweepRadius;
    const float radialSquared = localOrigin.x * localOrigin.x + localOrigin.z * localOrigin.z;
    if (radialSquared <= radius * radius && std::fabs(localOrigin.y) <= halfHeight)
    {
        _distance = 0.0f;
        _normal = -_direction;
        return true;
    }

    bool isHit = false;
    float closestDistance = _maxDistance;
    Vector3 closestNormal{};
    const auto consider = [&isHit, &closestDistance, &closestNormal, _maxDistance](float _candidateDistance, const Vector3& _candidateNormal)
    {
        if (_candidateDistance >= 0.0f && _candidateDistance <= _maxDistance && (!isHit || _candidateDistance < closestDistance))
        {
            isHit = true;
            closestDistance = _candidateDistance;
            closestNormal = _candidateNormal;
        }
    };
    const float quadraticA = _direction.x * _direction.x + _direction.z * _direction.z;
    const float quadraticB = 2.0f * (localOrigin.x * _direction.x + localOrigin.z * _direction.z);
    const float quadraticC = radialSquared - radius * radius;
    if (quadraticA > 0.000001f)
    {
        const float discriminant = quadraticB * quadraticB - 4.0f * quadraticA * quadraticC;
        if (discriminant >= 0.0f)
        {
            const float candidateDistance = (-quadraticB - std::sqrt(discriminant)) / (2.0f * quadraticA);
            const Vector3 point = localOrigin + _direction * candidateDistance;
            if (std::fabs(point.y) <= halfHeight)
            {
                Vector3 candidateNormal{ point.x, 0.0f, point.z };
                candidateNormal.Normalize();
                consider(candidateDistance, candidateNormal);
            }
        }
    }
    if (std::fabs(_direction.y) > 0.000001f)
    {
        for (const float capY : { -halfHeight, halfHeight })
        {
            const float candidateDistance = (capY - localOrigin.y) / _direction.y;
            const Vector3 point = localOrigin + _direction * candidateDistance;
            if (point.x * point.x + point.z * point.z <= radius * radius)
            {
                float capNormalY = 1.0f;
                if (capY < 0.0f)
                {
                    capNormalY = -1.0f;
                }
                consider(candidateDistance, Vector3{ 0.0f, capNormalY, 0.0f });
            }
        }
    }
    if (!isHit)
    {
        return false;
    }
    _distance = closestDistance;
    _normal = closestNormal;
    return true;
}

/**
 * @brief 2つのColliderが精密判定候補かをAABBで判定します。
 * @param[in] _a 判定するColliderです。
 * @param[in] _b 判定するColliderです。
 * @return AABBが重なる場合、または有限AABBを持たない形状を含む場合はtrueです。
 */
bool CollisionSystem3D::IsBroadPhaseCandidate(
    const Collider3DComponent* _a,
    const Collider3DComponent* _b)
{
    BoundingAABB3D boundsA;
    BoundingAABB3D boundsB;
    const bool isFiniteAabbAAvailable = IsFiniteAabbAvailable(_a, boundsA);
    const bool isFiniteAabbBAvailable = IsFiniteAabbAvailable(_b, boundsB);

    // Planeなどの無限形状は有限AABBで除外できないため、精密判定へ渡します。
    if (!isFiniteAabbAAvailable || !isFiniteAabbBAvailable)
    {
        return true;
    }

    return CollisionMath3D::CheckAABBAABB(boundsA, boundsB);
}

/**
 * @brief Colliderを内包するワールドAABBを取得できるかを確認します。
 * @param[in] _collider AABBを取得するColliderです。
 * @param[out] _bounds 取得したワールドAABBです。
 * @return 有限AABBを取得できた場合はtrueです。
 */
bool CollisionSystem3D::IsFiniteAabbAvailable(
    const Collider3DComponent* _collider,
    BoundingAABB3D& _bounds)
{
    if (_collider == nullptr || _collider->GetOwner() == nullptr)
    {
        return false;
    }

    const Vector3 center = _collider->GetOwner()->GetTransform().m_position;

    if (const auto* cube = dynamic_cast<const CubeCollider3DComponent*>(_collider))
    {
        _bounds = GetCubeWorldAabb(*cube);
        return true;
    }

    if (const auto* sphere = dynamic_cast<const SphereCollider3DComponent*>(_collider))
    {
        const float radius = std::fabs(sphere->GetRadius());
        _bounds = CollisionMath3D::MakeAABB(center, Vector3{ radius, radius, radius });
        return true;
    }

    if (const auto* capsule = dynamic_cast<const CapsuleCollider3DComponent*>(_collider))
    {
        const float radius = capsule->GetRadius();
        _bounds = CollisionMath3D::MakeAABB(
            center,
            Vector3{ radius, capsule->GetHalfHeight(), radius });
        return true;
    }

    if (const auto* cylinder = dynamic_cast<const CylinderCollider3DComponent*>(_collider))
    {
        const float radius = cylinder->GetRadius();
        _bounds = CollisionMath3D::MakeAABB(
            center,
            Vector3{ radius, cylinder->GetHalfHeight(), radius });
        return true;
    }

    return false;
}

CollisionResult3D CollisionSystem3D::CheckCollision(Collider3DComponent* _a, Collider3DComponent* _b)
{
    const CubeCollider3DComponent* cubeA = dynamic_cast<const CubeCollider3DComponent*>(_a);
    const CubeCollider3DComponent* cubeB = dynamic_cast<const CubeCollider3DComponent*>(_b);

    if (cubeA != nullptr && cubeB != nullptr)
    {
        return CheckCubeCube(*cubeA, *cubeB);
    }

    const SphereCollider3DComponent* sphereA = dynamic_cast<SphereCollider3DComponent*>(_a);
    const SphereCollider3DComponent* sphereB = dynamic_cast<SphereCollider3DComponent*>(_b);
    const PlaneCollider3DComponent* planeA = dynamic_cast<const PlaneCollider3DComponent*>(_a);
    const PlaneCollider3DComponent* planeB = dynamic_cast<const PlaneCollider3DComponent*>(_b);
    const CapsuleCollider3DComponent* capsuleA = dynamic_cast<const CapsuleCollider3DComponent*>(_a);
    const CapsuleCollider3DComponent* capsuleB = dynamic_cast<const CapsuleCollider3DComponent*>(_b);
    const CylinderCollider3DComponent* cylinderA = dynamic_cast<const CylinderCollider3DComponent*>(_a);
    const CylinderCollider3DComponent* cylinderB = dynamic_cast<const CylinderCollider3DComponent*>(_b);

    if (sphereA != nullptr && sphereB != nullptr)
    {
        return CheckSphereSphere(*sphereA, *sphereB);
    }

    if (cubeA != nullptr && sphereB != nullptr)
    {
        return CheckCubeSphere(*cubeA, *sphereB);
    }

    if (sphereA != nullptr && cubeB != nullptr)
    {
        return MakeReversedResult(CheckCubeSphere(*cubeB, *sphereA));
    }

    if (cubeA != nullptr && capsuleB != nullptr)
    {
        return CheckCubeCapsule(*cubeA, *capsuleB);
    }

    if (capsuleA != nullptr && cubeB != nullptr)
    {
        return MakeReversedResult(CheckCubeCapsule(*cubeB, *capsuleA));
    }

    if (capsuleA != nullptr && capsuleB != nullptr)
    {
        return CheckCapsuleCapsule(*capsuleA, *capsuleB);
    }

    if (capsuleA != nullptr && sphereB != nullptr)
    {
        return CheckCapsuleSphere(*capsuleA, *sphereB);
    }

    if (sphereA != nullptr && capsuleB != nullptr)
    {
        return MakeReversedResult(CheckCapsuleSphere(*capsuleB, *sphereA));
    }

    if (cubeA != nullptr && cylinderB != nullptr)
    {
        return CheckCubeCylinder(*cubeA, *cylinderB);
    }

    if (cylinderA != nullptr && cubeB != nullptr)
    {
        return MakeReversedResult(CheckCubeCylinder(*cubeB, *cylinderA));
    }

    if (cylinderA != nullptr && cylinderB != nullptr)
    {
        return CheckCylinderCylinder(*cylinderA, *cylinderB);
    }

    if (cylinderA != nullptr && sphereB != nullptr)
    {
        return CheckCylinderSphere(*cylinderA, *sphereB);
    }

    if (sphereA != nullptr && cylinderB != nullptr)
    {
        return MakeReversedResult(CheckCylinderSphere(*cylinderB, *sphereA));
    }

    if (capsuleA != nullptr && cylinderB != nullptr)
    {
        return CheckCapsuleCylinder(*capsuleA, *cylinderB);
    }

    if (cylinderA != nullptr && capsuleB != nullptr)
    {
        return MakeReversedResult(CheckCapsuleCylinder(*capsuleB, *cylinderA));
    }

    if (capsuleA != nullptr && planeB != nullptr)
    {
        return CheckCapsulePlane(*capsuleA, *planeB);
    }

    if (planeA != nullptr && capsuleB != nullptr)
    {
        return MakeReversedResult(CheckCapsulePlane(*capsuleB, *planeA));
    }

    if (cylinderA != nullptr && planeB != nullptr)
    {
        return CheckCylinderPlane(*cylinderA, *planeB);
    }

    if (planeA != nullptr && cylinderB != nullptr)
    {
        return MakeReversedResult(CheckCylinderPlane(*cylinderB, *planeA));
    }

    if (sphereA != nullptr && planeB != nullptr)
    {
        return CheckSpherePlane(*sphereA, *planeB);
    }

    if (planeA != nullptr && sphereB != nullptr)
    {
        return MakeReversedResult(CheckSpherePlane(*sphereB, *planeA));
    }

    return CollisionResult3D{};
}

CollisionResult3D CollisionSystem3D::CheckCubeCube(const CubeCollider3DComponent& _a, const CubeCollider3DComponent& _b)
{
    const Vector3 centerA = _a.GetOwner()->GetTransform().m_position;
    const Vector3 centerB = _b.GetOwner()->GetTransform().m_position;
    const Transform& transformA = _a.GetOwner()->GetTransform();
    const Transform& transformB = _b.GetOwner()->GetTransform();
    const Vector3 axesA[] = {
        Vector3::Transform(Vector3{ 1.0f, 0.0f, 0.0f }, transformA.m_rotation),
        Vector3::Transform(Vector3{ 0.0f, 1.0f, 0.0f }, transformA.m_rotation),
        Vector3::Transform(Vector3{ 0.0f, 0.0f, 1.0f }, transformA.m_rotation) };
    const Vector3 axesB[] = {
        Vector3::Transform(Vector3{ 1.0f, 0.0f, 0.0f }, transformB.m_rotation),
        Vector3::Transform(Vector3{ 0.0f, 1.0f, 0.0f }, transformB.m_rotation),
        Vector3::Transform(Vector3{ 0.0f, 0.0f, 1.0f }, transformB.m_rotation) };
    const Vector3 halfA = _a.GetHalfExtents();
    const Vector3 halfB = _b.GetHalfExtents();
    const float extentsA[] = { halfA.x, halfA.y, halfA.z };
    const float extentsB[] = { halfB.x, halfB.y, halfB.z };
    Vector3 separatingAxes[15];
    int axisCount = 0;
    for (int index = 0; index < 3; ++index)
    {
        separatingAxes[axisCount++] = axesA[index];
        separatingAxes[axisCount++] = axesB[index];
    }
    for (int left = 0; left < 3; ++left)
    {
        for (int right = 0; right < 3; ++right)
        {
            const Vector3 cross = axesA[left].Cross(axesB[right]);
            if (cross.LengthSquared() > 0.000001f)
            {
                separatingAxes[axisCount++] = cross;
            }
        }
    }
    const Vector3 centerDifference = centerB - centerA;
    CollisionResult3D result;
    result.m_isHit = true;
    result.m_penetration = (std::numeric_limits<float>::max)();
    for (int index = 0; index < axisCount; ++index)
    {
        Vector3 axis = separatingAxes[index];
        axis.Normalize();
        float radiusA = 0.0f;
        float radiusB = 0.0f;
        for (int axisIndex = 0; axisIndex < 3; ++axisIndex)
        {
            radiusA += extentsA[axisIndex] * std::fabs(axis.Dot(axesA[axisIndex]));
            radiusB += extentsB[axisIndex] * std::fabs(axis.Dot(axesB[axisIndex]));
        }
        const float overlap = radiusA + radiusB - std::fabs(centerDifference.Dot(axis));
        if (overlap <= 0.0f)
        {
            return CollisionResult3D{};
        }
        if (overlap < result.m_penetration)
        {
            result.m_penetration = overlap;
            if (centerDifference.Dot(axis) <= 0.0f)
            {
                result.m_normal = axis;
            }
            else
            {
                result.m_normal = -axis;
            }
        }
    }
    return result;
}

CollisionResult3D CollisionSystem3D::CheckSphereSphere(const SphereCollider3DComponent& _a, const SphereCollider3DComponent& _b)
{
    const BoundingSphere3D sphereA = CollisionMath3D::MakeSphere(_a.GetOwner()->GetTransform().m_position, _a.GetRadius());
    const BoundingSphere3D sphereB = CollisionMath3D::MakeSphere(_b.GetOwner()->GetTransform().m_position, _b.GetRadius());

    if (!CollisionMath3D::CheckSphereSphere(sphereA, sphereB))
    {
        return CollisionResult3D{};
    }

    const Vector3 diff = sphereA.m_center - sphereB.m_center;
    const float distanceSquared = diff.LengthSquared();
    const float radiusSum = sphereA.m_radius + sphereB.m_radius;

    CollisionResult3D result;
    result.m_isHit = true;

    if (distanceSquared > 0.0f)
    {
        const float distance = std::sqrt(distanceSquared);
        result.m_normal = diff / distance;
        result.m_penetration = radiusSum - distance;
    }
    else
    {
        result.m_normal = Vector3{ 1.0f, 0.0f, 0.0f };
        result.m_penetration = radiusSum;
    }

    return result;
}

CollisionResult3D CollisionSystem3D::CheckCubeSphere(const CubeCollider3DComponent& _cube, const SphereCollider3DComponent& _sphere)
{
    const Vector3 sphereCenter = _sphere.GetOwner()->GetTransform().m_position;
    Vector3 localSphereCenter;
    Vector3 unusedDirection;
    ToCubeLocal(_cube, sphereCenter, Vector3{}, localSphereCenter, unusedDirection);
    const BoundingAABB3D aabb = CollisionMath3D::MakeAABB(Vector3{}, _cube.GetHalfExtents());
    const BoundingSphere3D boundingSphere = CollisionMath3D::MakeSphere(
        localSphereCenter,
        _sphere.GetRadius()
    );

    if (!CollisionMath3D::CheckSphereAABB(boundingSphere, aabb))
    {
        return CollisionResult3D{};
    }

    const Vector3 closestPoint = CollisionMath3D::ClosestPointAABB(localSphereCenter, aabb);
    const Vector3 closestToSphere = localSphereCenter - closestPoint;
    const float distanceSquared = closestToSphere.LengthSquared();

    CollisionResult3D result;
    result.m_isHit = true;

    if (distanceSquared > 0.0f)
    {
        const float distance = std::sqrt(distanceSquared);
        result.m_normal = Vector3::Transform(-closestToSphere / distance, _cube.GetOwner()->GetTransform().m_rotation);
        result.m_penetration = boundingSphere.m_radius - distance;
        return result;
    }

    const float distanceToMinX = std::fabs(localSphereCenter.x - aabb.m_min.x);
    const float distanceToMaxX = std::fabs(aabb.m_max.x - localSphereCenter.x);
    const float distanceToMinY = std::fabs(localSphereCenter.y - aabb.m_min.y);
    const float distanceToMaxY = std::fabs(aabb.m_max.y - localSphereCenter.y);
    const float distanceToMinZ = std::fabs(localSphereCenter.z - aabb.m_min.z);
    const float distanceToMaxZ = std::fabs(aabb.m_max.z - localSphereCenter.z);

    float minDistance = distanceToMinX;
    Vector3 spherePushNormal{ -1.0f, 0.0f, 0.0f };

    if (distanceToMaxX < minDistance)
    {
        minDistance = distanceToMaxX;
        spherePushNormal = Vector3{ 1.0f, 0.0f, 0.0f };
    }

    if (distanceToMinY < minDistance)
    {
        minDistance = distanceToMinY;
        spherePushNormal = Vector3{ 0.0f, -1.0f, 0.0f };
    }

    if (distanceToMaxY < minDistance)
    {
        minDistance = distanceToMaxY;
        spherePushNormal = Vector3{ 0.0f, 1.0f, 0.0f };
    }

    if (distanceToMinZ < minDistance)
    {
        minDistance = distanceToMinZ;
        spherePushNormal = Vector3{ 0.0f, 0.0f, -1.0f };
    }

    if (distanceToMaxZ < minDistance)
    {
        minDistance = distanceToMaxZ;
        spherePushNormal = Vector3{ 0.0f, 0.0f, 1.0f };
    }

    result.m_normal = Vector3::Transform(-spherePushNormal, _cube.GetOwner()->GetTransform().m_rotation);
    result.m_penetration = boundingSphere.m_radius + minDistance;
    return result;
}

/**
 * @brief CubeColliderとCapsuleColliderの衝突情報を計算します。
 * @param[in] _cube 判定するCubeColliderです。
 * @param[in] _capsule 判定するCapsuleColliderです。
 * @return Cube側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCubeCapsule(
    const CubeCollider3DComponent& _cube,
    const CapsuleCollider3DComponent& _capsule)
{
    CollisionResult3D rotatedResult;
    if (CollisionShape3D::CheckObbCapsule(
        _cube.GetOwner()->GetTransform().m_position,
        _cube.GetOwner()->GetTransform().m_rotation,
        _cube.GetHalfExtents(),
        _capsule.GetOwner()->GetTransform().m_position,
        _capsule.GetRadius(),
        _capsule.GetSegmentHalfLength(),
        rotatedResult))
    {
        return rotatedResult;
    }
    return CollisionResult3D{};
}

/**
 * @brief 2つのCapsuleColliderの衝突情報を計算します。
 * @param[in] _a 判定するCapsuleColliderです。
 * @param[in] _b 判定するCapsuleColliderです。
 * @return a側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCapsuleCapsule(
    const CapsuleCollider3DComponent& _a,
    const CapsuleCollider3DComponent& _b)
{
    const Vector3 centerA = _a.GetOwner()->GetTransform().m_position;
    const Vector3 centerB = _b.GetOwner()->GetTransform().m_position;
    const float minAy = centerA.y - _a.GetSegmentHalfLength();
    const float maxAy = centerA.y + _a.GetSegmentHalfLength();
    const float minBy = centerB.y - _b.GetSegmentHalfLength();
    const float maxBy = centerB.y + _b.GetSegmentHalfLength();
    float pointAy = centerA.y;
    float pointBy = centerB.y;

    if (maxAy < minBy)
    {
        pointAy = maxAy;
        pointBy = minBy;
    }
    else if (maxBy < minAy)
    {
        pointAy = minAy;
        pointBy = maxBy;
    }
    else
    {
        const float overlapMinY = (std::max)(minAy, minBy);
        const float overlapMaxY = (std::min)(maxAy, maxBy);
        pointBy = (overlapMinY + overlapMaxY) * 0.5f;
        pointAy = pointBy;
    }

    const Vector3 pointA{ centerA.x, pointAy, centerA.z };
    const Vector3 pointB{ centerB.x, pointBy, centerB.z };
    const Vector3 difference = pointA - pointB;
    const float distanceSquared = difference.LengthSquared();
    const float radiusSum = _a.GetRadius() + _b.GetRadius();
    if (distanceSquared >= radiusSum * radiusSum)
    {
        return CollisionResult3D{};
    }

    CollisionResult3D result;
    result.m_isHit = true;
    if (distanceSquared > 0.0f)
    {
        const float distance = std::sqrt(distanceSquared);
        result.m_normal = difference / distance;
        result.m_penetration = radiusSum - distance;
    }
    else
    {
        result.m_normal = Vector3{ 1.0f, 0.0f, 0.0f };
        result.m_penetration = radiusSum;
    }
    return result;
}

/**
 * @brief CapsuleColliderとSphereColliderの衝突情報を計算します。
 * @param[in] _capsule 判定するCapsuleColliderです。
 * @param[in] _sphere 判定するSphereColliderです。
 * @return Capsule側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCapsuleSphere(
    const CapsuleCollider3DComponent& _capsule,
    const SphereCollider3DComponent& _sphere)
{
    const Vector3 capsuleCenter = _capsule.GetOwner()->GetTransform().m_position;
    const Vector3 sphereCenter = _sphere.GetOwner()->GetTransform().m_position;
    const float segmentHalfLength = _capsule.GetSegmentHalfLength();
    const Vector3 segmentPoint{
        capsuleCenter.x,
        std::clamp(
            sphereCenter.y,
            capsuleCenter.y - segmentHalfLength,
            capsuleCenter.y + segmentHalfLength),
        capsuleCenter.z
    };
    const Vector3 difference = segmentPoint - sphereCenter;
    const float distanceSquared = difference.LengthSquared();
    const float radiusSum = _capsule.GetRadius() + std::fabs(_sphere.GetRadius());
    if (distanceSquared >= radiusSum * radiusSum)
    {
        return CollisionResult3D{};
    }

    CollisionResult3D result;
    result.m_isHit = true;
    if (distanceSquared > 0.0f)
    {
        const float distance = std::sqrt(distanceSquared);
        result.m_normal = difference / distance;
        result.m_penetration = radiusSum - distance;
    }
    else
    {
        result.m_normal = Vector3{ 1.0f, 0.0f, 0.0f };
        result.m_penetration = radiusSum;
    }
    return result;
}

/**
 * @brief CubeColliderとCylinderColliderの衝突情報を計算します。
 * @param[in] _cube 判定するCubeColliderです。
 * @param[in] _cylinder 判定するCylinderColliderです。
 * @return Cube側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCubeCylinder(
    const CubeCollider3DComponent& _cube,
    const CylinderCollider3DComponent& _cylinder)
{
    CollisionResult3D rotatedResult;
    if (CollisionShape3D::CheckObbCylinder(
        _cube.GetOwner()->GetTransform().m_position,
        _cube.GetOwner()->GetTransform().m_rotation,
        _cube.GetHalfExtents(),
        _cylinder.GetOwner()->GetTransform().m_position,
        _cylinder.GetRadius(),
        _cylinder.GetHalfHeight(),
        rotatedResult))
    {
        return rotatedResult;
    }
    return CollisionResult3D{};
}

/**
 * @brief 2つのCylinderColliderの衝突情報を計算します。
 * @param[in] _a 判定するCylinderColliderです。
 * @param[in] _b 判定するCylinderColliderです。
 * @return a側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCylinderCylinder(
    const CylinderCollider3DComponent& _a,
    const CylinderCollider3DComponent& _b)
{
    const Vector3 centerA = _a.GetOwner()->GetTransform().m_position;
    const Vector3 centerB = _b.GetOwner()->GetTransform().m_position;
    const float overlapY = _a.GetHalfHeight() + _b.GetHalfHeight() - std::fabs(centerA.y - centerB.y);
    if (overlapY <= 0.0f)
    {
        return CollisionResult3D{};
    }

    const Vector3 radialDifference{ centerA.x - centerB.x, 0.0f, centerA.z - centerB.z };
    const float radialDistanceSquared = radialDifference.LengthSquared();
    const float radiusSum = _a.GetRadius() + _b.GetRadius();
    if (radialDistanceSquared >= radiusSum * radiusSum)
    {
        return CollisionResult3D{};
    }

    CollisionResult3D result;
    result.m_isHit = true;
    const float radialDistance = std::sqrt(radialDistanceSquared);
    if (radialDistance > 0.0f)
    {
        result.m_normal = radialDifference / radialDistance;
    }
    else
    {
        // 中心軸が重なると押し戻す方向が定まらないため、X方向を使います。
        result.m_normal = Vector3{ 1.0f, 0.0f, 0.0f };
    }
    result.m_penetration = radiusSum - radialDistance;
    if (overlapY < result.m_penetration)
    {
        result.m_penetration = overlapY;
        if (centerA.y >= centerB.y)
        {
            result.m_normal = Vector3{ 0.0f, 1.0f, 0.0f };
        }
        else
        {
            result.m_normal = Vector3{ 0.0f, -1.0f, 0.0f };
        }
    }
    return result;
}

/**
 * @brief CylinderColliderとSphereColliderの衝突情報を計算します。
 * @param[in] _cylinder 判定するCylinderColliderです。
 * @param[in] _sphere 判定するSphereColliderです。
 * @return Cylinder側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCylinderSphere(
    const CylinderCollider3DComponent& _cylinder,
    const SphereCollider3DComponent& _sphere)
{
    const Vector3 cylinderCenter = _cylinder.GetOwner()->GetTransform().m_position;
    const Vector3 sphereCenter = _sphere.GetOwner()->GetTransform().m_position;
    const float radius = _cylinder.GetRadius();
    const float minY = cylinderCenter.y - _cylinder.GetHalfHeight();
    const float maxY = cylinderCenter.y + _cylinder.GetHalfHeight();
    Vector3 closestPoint{
        sphereCenter.x,
        std::clamp(sphereCenter.y, minY, maxY),
        sphereCenter.z
    };
    Vector3 radialOffset{
        sphereCenter.x - cylinderCenter.x,
        0.0f,
        sphereCenter.z - cylinderCenter.z
    };
    const float radialDistance = std::sqrt(radialOffset.LengthSquared());
    if (radialDistance > radius)
    {
        closestPoint.x = cylinderCenter.x + radialOffset.x * (radius / radialDistance);
        closestPoint.z = cylinderCenter.z + radialOffset.z * (radius / radialDistance);
    }

    const Vector3 sphereOffset = sphereCenter - closestPoint;
    const float distanceSquared = sphereOffset.LengthSquared();
    const float sphereRadius = std::fabs(_sphere.GetRadius());
    if (distanceSquared >= sphereRadius * sphereRadius)
    {
        return CollisionResult3D{};
    }

    CollisionResult3D result;
    result.m_isHit = true;
    if (distanceSquared > 0.0f)
    {
        const float distance = std::sqrt(distanceSquared);
        result.m_normal = -sphereOffset / distance;
        result.m_penetration = sphereRadius - distance;
        return result;
    }

    const float sideDistance = radius - radialDistance;
    const float bottomDistance = sphereCenter.y - minY;
    const float topDistance = maxY - sphereCenter.y;
    float nearestFaceDistance = sideDistance;
    Vector3 spherePushNormal{ 1.0f, 0.0f, 0.0f };
    if (radialDistance > 0.0f)
    {
        spherePushNormal = radialOffset / radialDistance;
    }
    if (bottomDistance < nearestFaceDistance)
    {
        nearestFaceDistance = bottomDistance;
        spherePushNormal = Vector3{ 0.0f, -1.0f, 0.0f };
    }
    if (topDistance < nearestFaceDistance)
    {
        nearestFaceDistance = topDistance;
        spherePushNormal = Vector3{ 0.0f, 1.0f, 0.0f };
    }
    result.m_normal = -spherePushNormal;
    result.m_penetration = sphereRadius + nearestFaceDistance;
    return result;
}

/**
 * @brief CapsuleColliderとCylinderColliderの衝突情報を計算します。
 * @param[in] _capsule 判定するCapsuleColliderです。
 * @param[in] _cylinder 判定するCylinderColliderです。
 * @return Capsule側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCapsuleCylinder(
    const CapsuleCollider3DComponent& _capsule,
    const CylinderCollider3DComponent& _cylinder)
{
    const Vector3 capsuleCenter = _capsule.GetOwner()->GetTransform().m_position;
    const Vector3 cylinderCenter = _cylinder.GetOwner()->GetTransform().m_position;
    const float segmentMinY = capsuleCenter.y - _capsule.GetSegmentHalfLength();
    const float segmentMaxY = capsuleCenter.y + _capsule.GetSegmentHalfLength();
    const float cylinderMinY = cylinderCenter.y - _cylinder.GetHalfHeight();
    const float cylinderMaxY = cylinderCenter.y + _cylinder.GetHalfHeight();

    float segmentPointY = capsuleCenter.y;
    float cylinderPointY = cylinderCenter.y;
    if (segmentMaxY < cylinderMinY)
    {
        segmentPointY = segmentMaxY;
        cylinderPointY = cylinderMinY;
    }
    else if (segmentMinY > cylinderMaxY)
    {
        segmentPointY = segmentMinY;
        cylinderPointY = cylinderMaxY;
    }
    else
    {
        const float overlapMinY = (std::max)(segmentMinY, cylinderMinY);
        const float overlapMaxY = (std::min)(segmentMaxY, cylinderMaxY);
        cylinderPointY = (overlapMinY + overlapMaxY) * 0.5f;
        segmentPointY = cylinderPointY;
    }

    Vector3 radialDifference{
        capsuleCenter.x - cylinderCenter.x,
        0.0f,
        capsuleCenter.z - cylinderCenter.z
    };
    const float radialDistance = std::sqrt(radialDifference.LengthSquared());
    Vector3 cylinderPoint{ capsuleCenter.x, cylinderPointY, capsuleCenter.z };
    if (radialDistance > _cylinder.GetRadius())
    {
        cylinderPoint.x = cylinderCenter.x + radialDifference.x * (_cylinder.GetRadius() / radialDistance);
        cylinderPoint.z = cylinderCenter.z + radialDifference.z * (_cylinder.GetRadius() / radialDistance);
    }
    const Vector3 segmentPoint{ capsuleCenter.x, segmentPointY, capsuleCenter.z };
    const Vector3 difference = segmentPoint - cylinderPoint;
    const float distanceSquared = difference.LengthSquared();
    const float capsuleRadius = _capsule.GetRadius();
    if (distanceSquared >= capsuleRadius * capsuleRadius)
    {
        return CollisionResult3D{};
    }

    CollisionResult3D result;
    result.m_isHit = true;
    if (distanceSquared > 0.0f)
    {
        const float distance = std::sqrt(distanceSquared);
        result.m_normal = difference / distance;
        result.m_penetration = capsuleRadius - distance;
        return result;
    }

    const float radialPenetration = capsuleRadius + _cylinder.GetRadius() - radialDistance;
    const float upwardPenetration = cylinderMaxY - (capsuleCenter.y - _capsule.GetHalfHeight());
    const float downwardPenetration = (capsuleCenter.y + _capsule.GetHalfHeight()) - cylinderMinY;
    result.m_penetration = radialPenetration;
    if (radialDistance > 0.0f)
    {
        result.m_normal = radialDifference / radialDistance;
    }
    else
    {
        // 中心軸が重なると押し戻す方向が定まらないため、X方向を使います。
        result.m_normal = Vector3{ 1.0f, 0.0f, 0.0f };
    }
    if (upwardPenetration < result.m_penetration)
    {
        result.m_penetration = upwardPenetration;
        result.m_normal = Vector3{ 0.0f, 1.0f, 0.0f };
    }
    if (downwardPenetration < result.m_penetration)
    {
        result.m_penetration = downwardPenetration;
        result.m_normal = Vector3{ 0.0f, -1.0f, 0.0f };
    }
    return result;
}

/**
 * @brief CapsuleColliderとPlaneColliderの衝突情報を計算します。
 * @param[in] _capsule 判定するCapsuleColliderです。
 * @param[in] _plane 判定するPlaneColliderです。
 * @return Capsule側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCapsulePlane(
    const CapsuleCollider3DComponent& _capsule,
    const PlaneCollider3DComponent& _plane)
{
    Vector3 planeNormal = _plane.GetNormal();
    if (planeNormal.LengthSquared() <= 0.0f)
    {
        return CollisionResult3D{};
    }
    planeNormal.Normalize();

    const Vector3 center = _capsule.GetOwner()->GetTransform().m_position;
    const float segmentHalfLength = _capsule.GetSegmentHalfLength();
    const Vector3 bottom = center + Vector3{ 0.0f, -segmentHalfLength, 0.0f };
    const Vector3 top = center + Vector3{ 0.0f, segmentHalfLength, 0.0f };
    const float bottomDistance = bottom.Dot(planeNormal) - _plane.GetDistance();
    const float topDistance = top.Dot(planeNormal) - _plane.GetDistance();
    Vector3 segmentPoint = bottom;
    float signedDistance = bottomDistance;

    if (bottomDistance * topDistance <= 0.0f && bottomDistance != topDistance)
    {
        const float interpolation = bottomDistance / (bottomDistance - topDistance);
        segmentPoint = bottom + (top - bottom) * interpolation;
        signedDistance = 0.0f;
    }
    else if (std::fabs(topDistance) < std::fabs(bottomDistance))
    {
        segmentPoint = top;
        signedDistance = topDistance;
    }

    const float radius = _capsule.GetRadius();
    if (std::fabs(signedDistance) >= radius)
    {
        return CollisionResult3D{};
    }

    const float centerDistance = center.Dot(planeNormal) - _plane.GetDistance();
    CollisionResult3D result;
    result.m_isHit = true;
    if (centerDistance >= 0.0f)
    {
        result.m_normal = planeNormal;
    }
    else
    {
        result.m_normal = -planeNormal;
    }
    result.m_penetration = radius - std::fabs(signedDistance);
    return result;
}

/**
 * @brief CylinderColliderとPlaneColliderの衝突情報を計算します。
 * @param[in] _cylinder 判定するCylinderColliderです。
 * @param[in] _plane 判定するPlaneColliderです。
 * @return Cylinder側から見た衝突結果を返します。
 */
CollisionResult3D CollisionSystem3D::CheckCylinderPlane(
    const CylinderCollider3DComponent& _cylinder,
    const PlaneCollider3DComponent& _plane)
{
    Vector3 planeNormal = _plane.GetNormal();
    if (planeNormal.LengthSquared() <= 0.0f)
    {
        return CollisionResult3D{};
    }
    planeNormal.Normalize();

    const Vector3 center = _cylinder.GetOwner()->GetTransform().m_position;
    const float horizontalNormalLength = std::sqrt(
        planeNormal.x * planeNormal.x + planeNormal.z * planeNormal.z);
    const float projectedHalfExtent =
        _cylinder.GetRadius() * horizontalNormalLength
        + _cylinder.GetHalfHeight() * std::fabs(planeNormal.y);
    const float signedDistance = center.Dot(planeNormal) - _plane.GetDistance();
    if (std::fabs(signedDistance) >= projectedHalfExtent)
    {
        return CollisionResult3D{};
    }

    CollisionResult3D result;
    result.m_isHit = true;
    if (signedDistance >= 0.0f)
    {
        result.m_normal = planeNormal;
    }
    else
    {
        result.m_normal = -planeNormal;
    }
    result.m_penetration = projectedHalfExtent - std::fabs(signedDistance);
    return result;
}

CollisionResult3D CollisionSystem3D::CheckSpherePlane(const SphereCollider3DComponent& _sphere, const PlaneCollider3DComponent& _plane)
{
    Vector3 planeNormal = _plane.GetNormal();
    const float normalLengthSquared = planeNormal.LengthSquared();

    if (normalLengthSquared <= 0.0f)
    {
        return CollisionResult3D{};
    }

    // PlaneCollider3DComponentは設定時の正規化を強制していないため、判定時に法線を正規化します。
    planeNormal.Normalize();

    const Vector3 sphereCenter = _sphere.GetOwner()->GetTransform().m_position;
    const float signedDistance = sphereCenter.Dot(planeNormal) - _plane.GetDistance();
    const float sphereRadius = std::fabs(_sphere.GetRadius());

    if (std::fabs(signedDistance) > sphereRadius)
    {
        return CollisionResult3D{};
    }

    CollisionResult3D result;
    result.m_isHit = true;
    if (signedDistance >= 0.0f)
    {
        result.m_normal = planeNormal;
    }
    else
    {
        result.m_normal = -planeNormal;
    }
    result.m_penetration = sphereRadius - std::fabs(signedDistance);
    return result;
}


CollisionResult3D CollisionSystem3D::MakeHitResult()
{
    CollisionResult3D result;
    result.m_isHit = true;
    return result;
}


CollisionResult3D CollisionSystem3D::MakeReversedResult(const CollisionResult3D& _result)
{
    CollisionResult3D reversedResult = _result;
    reversedResult.m_normal = -reversedResult.m_normal;
    return reversedResult;
}

void CollisionSystem3D::ResolveCollision(Collider3DComponent* _a, Collider3DComponent* _b, const CollisionResult3D& _result)
{
    if (!_result.m_isHit || _result.m_penetration <= 0.0f)
    {
        return;
    }

    if (_a == nullptr || _b == nullptr || _a->IsTrigger() || _b->IsTrigger())
    {
        return;
    }

    const bool isStaticA = _a->IsStatic();
    const bool isStaticB = _b->IsStatic();

    if (isStaticA && isStaticB)
    {
        return;
    }

    if (isStaticA)
    {
        MoveColliderOwner(_b, -_result.m_normal * _result.m_penetration);
        return;
    }

    if (isStaticB)
    {
        MoveColliderOwner(_a, _result.m_normal * _result.m_penetration);
        return;
    }

    const Vector3 offset = _result.m_normal * (_result.m_penetration * 0.5f);
    MoveColliderOwner(_a, offset);
    MoveColliderOwner(_b, -offset);
}

void CollisionSystem3D::MoveColliderOwner(Collider3DComponent* _collider, const Vector3& _offset)
{
    if (_collider == nullptr)
    {
        return;
    }

    GameObject* owner = _collider->GetOwner();

    if (owner == nullptr)
    {
        return;
    }

    owner->GetTransform().m_position += _offset;
}

