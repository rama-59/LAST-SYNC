#pragma once

#include <cstddef>
#include <vector>

#include "09-Collision/CollisionPrimitive3D.h"
#include "11-Component/01-Collider/CollisionLayer.h"

class Collider3DComponent;
class CapsuleCollider3DComponent;
class CubeCollider3DComponent;
class CylinderCollider3DComponent;
class GameObject;
class PlaneCollider3DComponent;
class SphereCollider3DComponent;

/**
 * @brief Raycastで最も近くに命中したCollider情報です。
 */
struct RaycastHit3D
{
    bool m_isHit = false; //!< 有効なColliderへ命中した場合はtrueです。
    float m_distance = 0.0f; //!< Ray原点から命中点までの距離です。
    Vector3 m_point{}; //!< ワールド座標の命中点です。
    Vector3 m_normal{}; //!< 命中面からRay側を向くワールド法線です。
    Collider3DComponent* m_collider = nullptr; //!< 命中したColliderです。
};


/**
 * @brief 3D空間での衝突判定を管理するシステムです。
 */
class CollisionSystem3D
{
public:
    
    CollisionSystem3D();

	/**
	 * @brief Colliderを登録します。
	 * @param[in] _collider 登録するColliderです。
	 */
    void Register(Collider3DComponent* _collider);
	/**
	 * @brief Colliderを登録解除します。
	 * @param[in] _collider 登録解除するColliderです。
	 */
    void Unregister(Collider3DComponent* _collider);
	/**
	 * @brief 指定GameObjectが所有するColliderをすべて登録解除します。
	 * @param[in] _owner 登録解除するColliderの所有者です。
	 */
    void UnregisterByOwner(GameObject* _owner);

	/**
	* @brief 2つのCollisionLayerの衝突判定を有効/無効に設定します。
	* @param[in] _a 設定するCollisionLayerです。
	*/
    void SetLayerCollision(COLLISION_LAYER _a, COLLISION_LAYER _b, bool _enabled);
	/**
	* @brief 2つのCollisionLayerが衝突判定可能かを確認します。
	* @param[in] _a 判定するCollisionLayerです。
	*/
    bool ShouldCollide(COLLISION_LAYER _a, COLLISION_LAYER _b) const;

    /**
     * @brief 指定Rayと衝突可能なColliderのうち最も近い命中を取得します。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction Rayの進行方向です。関数内で正規化します。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[in] _queryLayer Rayが属するCollisionLayerです。
     * @param[in] _ignoredOwner 判定から除外するGameObjectです。不要な場合はnullptrです。
     * @param[in] _secondaryIgnoredOwner 追加で除外するGameObjectです。不要な場合はnullptrです。
     * @param[in] _sweepRadius Rayを球として掃引する半径です。0の場合は通常のRaycastです。
     * @return 最も近い命中情報です。入力不正または未命中の場合はIsHitがfalseです。
     * @note 対象形状はCube、Sphere、Capsule、Cylinder、Planeです。
     */
    RaycastHit3D Raycast(
        const Vector3& _origin,
        const Vector3& _direction,
        float _maxDistance,
        COLLISION_LAYER _queryLayer,
        const GameObject* _ignoredOwner = nullptr,
        const GameObject* _secondaryIgnoredOwner = nullptr,
        float _sweepRadius = 0.0f) const;

    void FixedUpdate();

    /**
     * @brief 直前のFixedUpdateで広域判定を行ったColliderペア数を取得します。
     * @return AABB広域判定または無限形状判定へ渡したペア数です。
     */
    std::size_t GetLastBroadPhasePairCount() const;

    /**
     * @brief 直前のFixedUpdateで精密判定を行ったColliderペア数を取得します。
     * @return 広域判定を通過して形状別判定へ渡したペア数です。
     */
    std::size_t GetLastNarrowPhasePairCount() const;

private:
	/**
	 * @brief 2つのColliderが精密判定候補かをAABBで判定します。
	 * @param[in] _a 判定するColliderです。
	 * @param[in] _b 判定するColliderです。
	 * @return AABBが重なる場合、または有限AABBを持たない形状を含む場合はtrueです。
	 */
    static bool IsBroadPhaseCandidate(
        const Collider3DComponent* _a,
        const Collider3DComponent* _b);

	/**
	 * @brief Colliderを内包するワールドAABBを取得できるかを確認します。
	 * @param[in] _collider AABBを取得するColliderです。
	 * @param[out] _bounds 取得したワールドAABBです。
	 * @return 有限AABBを取得できた場合はtrueです。
	 */
    static bool IsFiniteAabbAvailable(
        const Collider3DComponent* _collider,
        BoundingAABB3D& _bounds);

    /**
     * @brief Rayと1つの対応Colliderの命中距離と法線を求めます。
     * @param[in] _collider 判定するColliderです。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction 正規化済みRay方向です。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[in] _sweepRadius Rayを球として掃引する半径です。
     * @param[out] _distance Ray原点から命中点までの距離です。
     * @param[out] _normal 命中面からRay側を向く法線です。
     * @return 対応形状へ命中した場合はtrueです。
     */
    static bool IntersectRayCollider(
        const Collider3DComponent* _collider,
        const Vector3& _origin,
        const Vector3& _direction,
        float _maxDistance,
        float _sweepRadius,
        float& _distance,
        Vector3& _normal);

    /**
     * @brief Rayと軸平行境界ボックスの交差を判定します。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction 正規化済みRay方向です。
     * @param[in] _bounds 判定するAABBです。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[out] _distance Ray原点から命中点までの距離です。
     * @param[out] _normal 命中面からRay側を向く法線です。
     * @return 命中した場合はtrueです。
     */
    static bool IntersectRayAabb(
        const Vector3& _origin,
        const Vector3& _direction,
        const BoundingAABB3D& _bounds,
        float _maxDistance,
        float& _distance,
        Vector3& _normal);

    /**
     * @brief RayとSphere Colliderの交差を判定します。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction 正規化済みRay方向です。
     * @param[in] _sphere 判定するSphere Colliderです。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[in] _sweepRadius Rayを球として掃引する半径です。
     * @param[out] _distance Ray原点から命中点までの距離です。
     * @param[out] _normal 命中面からRay側を向く法線です。
     * @return 命中した場合はtrueです。
     */
    static bool IntersectRaySphere(
        const Vector3& _origin,
        const Vector3& _direction,
        const SphereCollider3DComponent& _sphere,
        float _maxDistance,
        float _sweepRadius,
        float& _distance,
        Vector3& _normal);

    /**
     * @brief RayとPlane Colliderの交差を判定します。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction 正規化済みRay方向です。
     * @param[in] _plane 判定するPlane Colliderです。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[in] _sweepRadius Rayを球として掃引する半径です。
     * @param[out] _distance Ray原点から命中点までの距離です。
     * @param[out] _normal 命中面からRay側を向く法線です。
     * @return 命中した場合はtrueです。
     */
    static bool IntersectRayPlane(
        const Vector3& _origin,
        const Vector3& _direction,
        const PlaneCollider3DComponent& _plane,
        float _maxDistance,
        float _sweepRadius,
        float& _distance,
        Vector3& _normal);

    /**
     * @brief RayとCapsule Colliderの交差を判定します。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction 正規化済みRay方向です。
     * @param[in] _capsule 判定するCapsule Colliderです。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[in] _sweepRadius Rayを球として掃引する半径です。
     * @param[out] _distance Ray原点から命中点までの距離です。
     * @param[out] _normal 命中面からRay側を向く法線です。
     * @return 命中した場合はtrueです。
     */
    static bool IntersectRayCapsule(
        const Vector3& _origin,
        const Vector3& _direction,
        const CapsuleCollider3DComponent& _capsule,
        float _maxDistance,
        float _sweepRadius,
        float& _distance,
        Vector3& _normal);

    /**
     * @brief RayとCylinder Colliderの交差を判定します。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction 正規化済みRay方向です。
     * @param[in] _cylinder 判定するCylinder Colliderです。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[in] _sweepRadius Rayを球として掃引する半径です。
     * @param[out] _distance Ray原点から命中点までの距離です。
     * @param[out] _normal 命中面からRay側を向く法線です。
     * @return 命中した場合はtrueです。
     */
    static bool IntersectRayCylinder(
        const Vector3& _origin,
        const Vector3& _direction,
        const CylinderCollider3DComponent& _cylinder,
        float _maxDistance,
        float _sweepRadius,
        float& _distance,
        Vector3& _normal);

	/**
	 * @brief 2つのColliderの衝突結果を判定します。
	 * @param[in] _a 判定するColliderです。
	 * @param[in] _b 判定するColliderです。
	 * @return 衝突結果を返します。
	 */
    static CollisionResult3D CheckCollision(Collider3DComponent* _a, Collider3DComponent* _b);
	/**
	 * @brief 2つのCubeColliderが衝突しているかを判定します。
	 * @param[in] _a 判定するCubeColliderです。
	 * @param[in] _b 判定するCubeColliderです。
	 * @return 衝突結果を返します。
	 */
    static CollisionResult3D CheckCubeCube(const CubeCollider3DComponent& _a, const CubeCollider3DComponent& _b);
	/**
	 * @brief 2つのSphereColliderが衝突しているかを判定します。
	 * @param[in] _a 判定するSphereColliderです。
	 * @param[in] _b 判定するSphereColliderです。
	 * @return 衝突結果を返します。
	 */
    static CollisionResult3D CheckSphereSphere(const SphereCollider3DComponent& _a, const SphereCollider3DComponent& _b);
	/**
	 * @brief CubeColliderとSphereColliderが衝突しているかを判定します。
	 * @param[in] _cube 判定するCubeColliderです。
	 * @param[in] _sphere 判定するSphereColliderです。
	 * @return 衝突結果を返します。
	 */
    static CollisionResult3D CheckCubeSphere(const CubeCollider3DComponent& _cube, const SphereCollider3DComponent& _sphere);

    /**
     * @brief CubeColliderとCapsuleColliderが衝突しているかを判定します。
     * @param[in] _cube 判定するCubeColliderです。
     * @param[in] _capsule 判定するCapsuleColliderです。
     * @return Cube側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCubeCapsule(
        const CubeCollider3DComponent& _cube,
        const CapsuleCollider3DComponent& _capsule);

    /**
     * @brief 2つのCapsuleColliderが衝突しているかを判定します。
     * @param[in] _a 判定するCapsuleColliderです。
     * @param[in] _b 判定するCapsuleColliderです。
     * @return a側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCapsuleCapsule(
        const CapsuleCollider3DComponent& _a,
        const CapsuleCollider3DComponent& _b);

    /**
     * @brief CapsuleColliderとSphereColliderが衝突しているかを判定します。
     * @param[in] _capsule 判定するCapsuleColliderです。
     * @param[in] _sphere 判定するSphereColliderです。
     * @return Capsule側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCapsuleSphere(
        const CapsuleCollider3DComponent& _capsule,
        const SphereCollider3DComponent& _sphere);

    /**
     * @brief CubeColliderとCylinderColliderが衝突しているかを判定します。
     * @param[in] _cube 判定するCubeColliderです。
     * @param[in] _cylinder 判定するCylinderColliderです。
     * @return Cube側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCubeCylinder(
        const CubeCollider3DComponent& _cube,
        const CylinderCollider3DComponent& _cylinder);

    /**
     * @brief 2つのCylinderColliderが衝突しているかを判定します。
     * @param[in] _a 判定するCylinderColliderです。
     * @param[in] _b 判定するCylinderColliderです。
     * @return a側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCylinderCylinder(
        const CylinderCollider3DComponent& _a,
        const CylinderCollider3DComponent& _b);

    /**
     * @brief CylinderColliderとSphereColliderが衝突しているかを判定します。
     * @param[in] _cylinder 判定するCylinderColliderです。
     * @param[in] _sphere 判定するSphereColliderです。
     * @return Cylinder側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCylinderSphere(
        const CylinderCollider3DComponent& _cylinder,
        const SphereCollider3DComponent& _sphere);

    /**
     * @brief CapsuleColliderとCylinderColliderが衝突しているかを判定します。
     * @param[in] _capsule 判定するCapsuleColliderです。
     * @param[in] _cylinder 判定するCylinderColliderです。
     * @return Capsule側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCapsuleCylinder(
        const CapsuleCollider3DComponent& _capsule,
        const CylinderCollider3DComponent& _cylinder);

    /**
     * @brief CapsuleColliderとPlaneColliderが衝突しているかを判定します。
     * @param[in] _capsule 判定するCapsuleColliderです。
     * @param[in] _plane 判定するPlaneColliderです。
     * @return Capsule側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCapsulePlane(
        const CapsuleCollider3DComponent& _capsule,
        const PlaneCollider3DComponent& _plane);

    /**
     * @brief CylinderColliderとPlaneColliderが衝突しているかを判定します。
     * @param[in] _cylinder 判定するCylinderColliderです。
     * @param[in] _plane 判定するPlaneColliderです。
     * @return Cylinder側から見た衝突結果を返します。
     */
    static CollisionResult3D CheckCylinderPlane(
        const CylinderCollider3DComponent& _cylinder,
        const PlaneCollider3DComponent& _plane);
    /**
     * @brief 球と平面が衝突しているかを判定します。
     * @param[in] _sphere 判定する球Colliderです。
     * @param[in] _plane 判定する平面Colliderです。
     * @return 衝突結果を返します。
     */
    static CollisionResult3D CheckSpherePlane(const SphereCollider3DComponent& _sphere, const PlaneCollider3DComponent& _plane);

    /**
     * @brief 衝突ありの簡易結果を作成します。
     * @return 衝突ありの結果を返します。
     */
    static CollisionResult3D MakeHitResult();

    /**
     * @brief 通知先Colliderを反転した衝突結果を作成します。
     * @param[in] _result 反転元の衝突結果です。
     * @return 法線を反転した衝突結果を返します。
     */
    static CollisionResult3D MakeReversedResult(const CollisionResult3D& _result);

    /**
     * @brief 衝突結果を使って最小限の位置補正を行います。
     * @param[in,out] _a 補正対象になる可能性があるColliderです。
     * @param[in,out] _b 補正対象になる可能性があるColliderです。
     * @param[in] _result a側から見た衝突結果です。
     */
    static void ResolveCollision(Collider3DComponent* _a, Collider3DComponent* _b, const CollisionResult3D& _result);

    /**
     * @brief Colliderの所有GameObjectを移動します。
     * @param[in,out] _collider 移動対象のColliderです。
     * @param[in] _offset 移動量です。
     */
    static void MoveColliderOwner(Collider3DComponent* _collider, const Vector3& _offset);

private:
    std::vector<Collider3DComponent*> m_colliders;
    bool m_layerMatrix[static_cast<std::size_t>(COLLISION_LAYER::COUNT)]
        [static_cast<std::size_t>(COLLISION_LAYER::COUNT)] {};
    std::size_t m_lastBroadPhasePairCount = 0;
    std::size_t m_lastNarrowPhasePairCount = 0;
};

