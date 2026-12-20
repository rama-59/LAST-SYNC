#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "03-Math/Quaternion.h"
#include "03-Math/Vector.h"
#include "09-Collision/CollisionPrimitive3D.h"
#include "HKGameShared/Physics/PlayerBody.h"

struct MapData;

/**
 * @brief 静的フィールドに配置する回転ボックス情報です。
 */
struct StaticObbCollider
{
    Vector3 m_center{}; //!< ワールド座標の中心位置です。
    Vector3 m_halfExtents{ 0.5f, 0.5f, 0.5f }; //!< ローカル軸ごとの半分の大きさです。
    Quaternion m_rotation{ 0.0f, 0.0f, 0.0f, 1.0f }; //!< ローカル座標からワールド座標への回転です。
    Quaternion m_inverseRotation{ 0.0f, 0.0f, 0.0f, 1.0f }; //!< ワールド座標からローカル座標への回転です。
    BoundingAABB3D m_worldBounds{}; //!< 空間グリッド検索に使うワールドAABBです。
    bool m_isGround = true; //!< Playerが接地可能な面として扱う場合はtrueです。
};

/**
 * @brief プレイヤーCapsuleの移動後状態を表します。
 */
struct PlayerMovementCollisionResult
{
    Vector3 m_position{}; //!< 衝突解決後のCapsule中心位置です。
    bool m_isGrounded = false; //!< 歩行可能な床へ接触した場合はtrueです。
    bool m_isCeilingHit = false; //!< 天井へ接触した場合はtrueです。
};
/**
 * @brief 静的フィールドとプレイヤーCapsuleの高速衝突判定を管理します。
 * @note 静的OBBを空間グリッドへ事前登録し、移動範囲周辺だけを詳細判定します。
 *       候補収集領域を再利用するため、同じインスタンスはSimulation単一スレッドから使用します。
 */
class StaticFieldCollision
{
public:
    /**
     * @brief マップデータから静的フィールド衝突情報を構築します。
     * @param[in] _mapData 構築元のマップデータです。
     */
    void Build(const MapData& _mapData);

    /**
     * @brief 登録済みの静的フィールド衝突情報を破棄します。
     */
    void Clear();

    /**
     * @brief Capsuleを静的フィールドへ衝突させながら移動します。
     * @param[in] _startPosition 移動前のCapsule中心位置です。
     * @param[in] _displacement この固定Tickで移動する量です。
     * @return 衝突解決後のCapsule中心位置を返します。
     */
    Vector3 ResolvePlayerMovement(
        const Vector3& _startPosition,
        const Vector3& _displacement) const;

    /**
     * @brief Capsuleを静的フィールドへ衝突させ、接地状態を含む結果を取得します。
     * @param[in] _startPosition 移動前のCapsule中心位置です。
     * @param[in] _displacement この固定Tickで移動する量です。
     * @return 衝突解決後の位置、接地、天井接触状態を返します。
     */
    PlayerMovementCollisionResult ResolvePlayerMovementWithState(
        const Vector3& _startPosition,
        const Vector3& _displacement,
        float _crouchStep = 0.0f) const;

    /** @brief 指定した立位カプセルが静的障害物へめり込むかを調べます。 */
    bool OverlapsStandingBody(const Vector3& _position, bool _isStandingUp = true) const;

    /** @brief 進行方向に低い障害物があり、その上に通過空間があるか調べます。 */
    bool CanVault(const Vector3& _position, const Vector3& _move) const;

    /**
     * @brief 登録済み静的Collider数を取得します。
     * @return 登録済みの個数を返します。
     */
    std::size_t GetColliderCount() const;

private:
    /**
     * @brief 空間グリッドの1セルを識別する座標です。
     */
    struct GridCell
    {
        int m_x = 0;
        int m_y = 0;
        int m_z = 0;

        /**
         * @brief 2つのセル座標が一致するか判定します。
         * @param[in] _other 比較対象です。
         * @return 一致する場合はtrueを返します。
         */
        bool operator==(const GridCell& _other) const = default;
    };

    /**
     * @brief GridCellをunordered_mapで使用するためのハッシュを生成します。
     */
    struct GridCellHash
    {
        /**
         * @brief セル座標のハッシュ値を計算します。
         * @param[in] _cell 計算対象のセル座標です。
         * @return ハッシュ値を返します。
         */
        std::size_t operator()(const GridCell& _cell) const;
    };

    /**
     * @brief 指定移動範囲と重なる静的Collider候補を収集します。
     * @param[in] _startPosition 移動開始位置です。
     * @param[in] _endPosition 移動終了位置です。
     * @param[out] _candidates Collider番号の出力先です。
     */
    void QueryCandidates(
        const Vector3& _startPosition,
        const Vector3& _endPosition,
        std::vector<std::uint32_t>& _candidates) const;

    /**
     * @brief 指定位置でのCapsuleめり込みを解消します。
     * @param[in,out] _position 判定と補正を行うCapsule中心位置です。
     * @param[in] _candidates 判定対象のCollider番号です。
     * @param[out] _isWalkableSurfaceFound 登れる面へ接触した場合はtrueになります。
     * @param[out] _isCeilingFound 天井へ接触した場合はtrueになります。
     */
    void ResolvePenetration(
        Vector3& _position,
        const std::vector<std::uint32_t>& _candidates,
        bool& _isWalkableSurfaceFound,
        bool& _isCeilingFound,
        float _crouchStep) const;

    /**
     * @brief Capsuleと回転ボックスの衝突情報を計算します。
     * @param[in] _capsulePosition Capsule中心位置です。
     * @param[in] _collider 判定対象の回転ボックスです。
     * @param[out] _result 衝突結果の出力先です。
     * @return 衝突している場合はtrueを返します。
     */
    static bool CheckCapsuleObb(
        const Vector3& _capsulePosition,
        const StaticObbCollider& _collider,
        CollisionResult3D& _result,
        float _crouchStep);

private:
    std::vector<StaticObbCollider> m_colliders; //!< 連続配置した静的OBB一覧です。
    std::unordered_map<GridCell, std::vector<std::uint32_t>, GridCellHash> m_grid; //!< 静的OBBの空間グリッドです。
    std::vector<std::uint32_t> m_globalColliderIndices; //!< 巨大なため全検索へ含めるCollider番号です。
    mutable std::vector<std::uint32_t> m_queryVisitStamps; //!< 候補の重複登録を避ける世代番号です。
    mutable std::vector<std::uint32_t> m_candidateScratch; //!< 固定Tick中の動的確保を避ける候補収集領域です。
    mutable std::uint32_t m_queryStamp = 0; //!< 現在の候補検索世代です。
};

