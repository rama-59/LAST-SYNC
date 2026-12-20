#include "StaticFieldCollision.h"

#include "12-Network/BattleProtocolContract.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include "HKGameShared/World/Map/MapData.h"

namespace
{
    constexpr float GRID_CELL_SIZE = 4.0f;
    constexpr int MAX_GRID_CELLS_PER_COLLIDER = 4096;
    constexpr int MAX_MOVEMENT_SUB_STEPS = 64;
    constexpr int MAX_PENETRATION_ITERATIONS = 4;
    /**
     * @brief 1サブステップで進める最大距離を求めます。
     * @return Capsule半径の半分です。
     */
    float GetMaxMovementStep()
    {
        return PlayerBody::GetRadius() * 0.5f;
    }
    constexpr float GROUND_SNAP_DISTANCE = 0.15f;
    constexpr float COLLISION_EPSILON = 0.00001f;
    constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
    constexpr float WALKABLE_NORMAL_Y = 0.64278760968f;

    /**
     * @brief 浮動小数点値を空間グリッド座標へ変換します。
     * @param[in] _value 変換するワールド座標です。
     * @return 対応するセル座標を返します。
     */
    int ToCellCoordinate(float _value)
    {
        return static_cast<int>(std::floor(_value / GRID_CELL_SIZE));
    }

    /**
     * @brief ベクトルの各成分を絶対値へ変換します。
     * @param[in] _value 変換するベクトルです。
     * @return 各成分の絶対値を返します。
     */
    Vector3 AbsVector(const Vector3& _value)
    {
        return Vector3{ std::abs(_value.x), std::abs(_value.y), std::abs(_value.z) };
    }

    /**
     * @brief 回転OBBを内包するワールドAABBを計算します。
     * @param[in] _collider 計算対象のOBBです。
     * @return 計算したワールドAABBを返します。
     */
    BoundingAABB3D CalculateWorldBounds(const StaticObbCollider& _collider)
    {
        const Vector3 axisX = AbsVector(Vector3::Transform(
            Vector3{ _collider.m_halfExtents.x, 0.0f, 0.0f },
            _collider.m_rotation));
        const Vector3 axisY = AbsVector(Vector3::Transform(
            Vector3{ 0.0f, _collider.m_halfExtents.y, 0.0f },
            _collider.m_rotation));
        const Vector3 axisZ = AbsVector(Vector3::Transform(
            Vector3{ 0.0f, 0.0f, _collider.m_halfExtents.z },
            _collider.m_rotation));
        const Vector3 worldHalfExtents = axisX + axisY + axisZ;
        return BoundingAABB3D{
            _collider.m_center - worldHalfExtents,
            _collider.m_center + worldHalfExtents
        };
    }

    /**
     * @brief 点をAABB内へクランプします。
     * @param[in] _point クランプする点です。
     * @param[in] _halfExtents 原点中心AABBの半分の大きさです。
     * @return AABB上または内部の点を返します。
     */
    Vector3 ClampPointToLocalBox(const Vector3& _point, const Vector3& _halfExtents)
    {
        return Vector3{
            (std::clamp)(_point.x, -_halfExtents.x, _halfExtents.x),
            (std::clamp)(_point.y, -_halfExtents.y, _halfExtents.y),
            (std::clamp)(_point.z, -_halfExtents.z, _halfExtents.z)
        };
    }

    /**
     * @brief 線分上の指定比率にある点を取得します。
     * @param[in] _start 線分の始点です。
     * @param[in] _direction 始点から終点へのベクトルです。
     * @param[in] _ratio 線分上の比率です。
     * @return 線分上の点を返します。
     */
    Vector3 GetSegmentPoint(
        const Vector3& _start,
        const Vector3& _direction,
        float _ratio)
    {
        return _start + _direction * _ratio;
    }

    /**
     * @brief 線分と原点中心AABBの最近接点を厳密に計算します。
     * @param[in] _segmentStart ローカル座標の線分始点です。
     * @param[in] _segmentEnd ローカル座標の線分終点です。
     * @param[in] _halfExtents AABBの半分の大きさです。
     * @param[out] _segmentPoint 線分側の最近接点です。
     * @param[out] _boxPoint AABB側の最近接点です。
     * @return 最近接距離の2乗を返します。
     */
    float ClosestPointsSegmentBox(
        const Vector3& _segmentStart,
        const Vector3& _segmentEnd,
        const Vector3& _halfExtents,
        Vector3& _segmentPoint,
        Vector3& _boxPoint)
    {
        const Vector3 direction = _segmentEnd - _segmentStart;
        std::array<float, 8> breakpoints{};
        std::size_t breakpointCount = 0;
        breakpoints[breakpointCount++] = 0.0f;
        breakpoints[breakpointCount++] = 1.0f;

        const std::array<float, 3> starts{ _segmentStart.x, _segmentStart.y, _segmentStart.z };
        const std::array<float, 3> directions{ direction.x, direction.y, direction.z };
        const std::array<float, 3> extents{ _halfExtents.x, _halfExtents.y, _halfExtents.z };

        for (std::size_t axis = 0; axis < directions.size(); ++axis)
        {
            if (std::abs(directions[axis]) <= COLLISION_EPSILON)
            {
                // この軸方向へほとんど動かない場合は、境界を横切る分割位置を計算しません。
                continue;
            }

            for (const float boundary : { -extents[axis], extents[axis] })
            {
                const float ratio = (boundary - starts[axis]) / directions[axis];
                if (ratio > 0.0f && ratio < 1.0f)
                {
                    breakpoints[breakpointCount++] = ratio;
                }
            }
        }

        std::sort(breakpoints.begin(), breakpoints.begin() + breakpointCount);
        breakpointCount = static_cast<std::size_t>(std::unique(
            breakpoints.begin(),
            breakpoints.begin() + breakpointCount,
            [](float _a, float _b)
            {
                return std::abs(_a - _b) <= COLLISION_EPSILON;
            }) - breakpoints.begin());

        float bestDistanceSquared = (std::numeric_limits<float>::max)();
        float bestRatio = 0.0f;

        const auto evaluateRatio = [&](float _ratio)
        {
            const Vector3 currentSegmentPoint = GetSegmentPoint(_segmentStart, direction, _ratio);
            const Vector3 currentBoxPoint = ClampPointToLocalBox(currentSegmentPoint, _halfExtents);
            const float distanceSquared = Vector3::DistanceSquared(
                currentSegmentPoint,
                currentBoxPoint);
            if (distanceSquared < bestDistanceSquared)
            {
                bestDistanceSquared = distanceSquared;
                bestRatio = _ratio;
            }
        };

        for (std::size_t index = 0; index + 1 < breakpointCount; ++index)
        {
            const float intervalStart = breakpoints[index];
            const float intervalEnd = breakpoints[index + 1];
            const float middleRatio = (intervalStart + intervalEnd) * 0.5f;
            const Vector3 middlePoint = GetSegmentPoint(_segmentStart, direction, middleRatio);
            const std::array<float, 3> middleValues{ middlePoint.x, middlePoint.y, middlePoint.z };

            float quadraticA = 0.0f;
            float quadraticB = 0.0f;
            for (std::size_t axis = 0; axis < directions.size(); ++axis)
            {
                float boundary = 0.0f;
                bool isOutside = false;
                if (middleValues[axis] < -extents[axis])
                {
                    boundary = -extents[axis];
                    isOutside = true;
                }
                else if (middleValues[axis] > extents[axis])
                {
                    boundary = extents[axis];
                    isOutside = true;
                }

                if (isOutside)
                {
                    quadraticA += directions[axis] * directions[axis];
                    quadraticB += directions[axis] * (starts[axis] - boundary);
                }
            }

            evaluateRatio(intervalStart);
            evaluateRatio(intervalEnd);
            if (quadraticA > COLLISION_EPSILON)
            {
                evaluateRatio((std::clamp)(
                    -quadraticB / quadraticA,
                    intervalStart,
                    intervalEnd));
            }
        }

        _segmentPoint = GetSegmentPoint(_segmentStart, direction, bestRatio);
        _boxPoint = ClampPointToLocalBox(_segmentPoint, _halfExtents);
        return bestDistanceSquared;
    }

    /**
     * @brief OBB内部の点から最も近い面と外向き法線を求めます。
     * @param[in] _point OBBローカル座標の点です。
     * @param[in] _halfExtents OBBの半分の大きさです。
     * @param[out] _facePoint 最も近い面上の点です。
     * @param[out] _faceNormal 最も近い面の外向き法線です。
     * @return 点から面までの距離を返します。
     */
    float FindNearestBoxFace(
        const Vector3& _point,
        const Vector3& _halfExtents,
        Vector3& _facePoint,
        Vector3& _faceNormal)
    {
        const std::array<float, 6> distances{
            _point.x + _halfExtents.x,
            _halfExtents.x - _point.x,
            _point.y + _halfExtents.y,
            _halfExtents.y - _point.y,
            _point.z + _halfExtents.z,
            _halfExtents.z - _point.z
        };
        const auto nearestIt = std::min_element(distances.begin(), distances.end());
        const std::size_t nearestIndex = static_cast<std::size_t>(nearestIt - distances.begin());

        _facePoint = _point;
        switch (nearestIndex)
        {
        case 0:
            _facePoint.x = -_halfExtents.x;
            _faceNormal = Vector3{ -1.0f, 0.0f, 0.0f };
            break;
        case 1:
            _facePoint.x = _halfExtents.x;
            _faceNormal = Vector3{ 1.0f, 0.0f, 0.0f };
            break;
        case 2:
            _facePoint.y = -_halfExtents.y;
            _faceNormal = Vector3{ 0.0f, -1.0f, 0.0f };
            break;
        case 3:
            _facePoint.y = _halfExtents.y;
            _faceNormal = Vector3{ 0.0f, 1.0f, 0.0f };
            break;
        case 4:
            _facePoint.z = -_halfExtents.z;
            _faceNormal = Vector3{ 0.0f, 0.0f, -1.0f };
            break;
        default:
            _facePoint.z = _halfExtents.z;
            _faceNormal = Vector3{ 0.0f, 0.0f, 1.0f };
            break;
        }
        return *nearestIt;
    }
}
/**
 * @brief セル座標のハッシュ値を計算する関数です。
 * @param[in] _cell 計算対象のセル座標です。
 * @return ハッシュ値を返します。
 */
std::size_t StaticFieldCollision::GridCellHash::operator()(const GridCell& _cell) const
{
    const std::size_t hashX = std::hash<int>{}(_cell.m_x);
    const std::size_t hashY = std::hash<int>{}(_cell.m_y);
    const std::size_t hashZ = std::hash<int>{}(_cell.m_z);
    return hashX ^ (hashY << 1) ^ (hashZ << 7);
}

/**
 * @brief マップデータから静的フィールド衝突情報を構築する関数です。
 * @param[in] _mapData 構築元のマップデータです。
 */
void StaticFieldCollision::Build(const MapData& _mapData)
{
    Clear();
    m_colliders.reserve(_mapData.m_objects.size());

    for (const MapObjectData& objectData : _mapData.m_objects)
    {
        if (objectData.m_type == MAP_OBJECT_TYPE::PLAYER_SPAWN || !objectData.m_hasCollision)
        {
            continue;
        }

        StaticObbCollider collider;
        collider.m_center = objectData.m_position;
        collider.m_halfExtents = Vector3{
            std::abs(objectData.m_scale.x) * objectData.m_collisionHalfExtents.x,
            std::abs(objectData.m_scale.y) * objectData.m_collisionHalfExtents.y,
            std::abs(objectData.m_scale.z) * objectData.m_collisionHalfExtents.z
        };
        collider.m_rotation = Quaternion::CreateFromYawPitchRoll(
            objectData.m_rotationDegrees.y * DEGREES_TO_RADIANS,
            objectData.m_rotationDegrees.x * DEGREES_TO_RADIANS,
            objectData.m_rotationDegrees.z * DEGREES_TO_RADIANS);
        collider.m_rotation.Normalize();
        collider.m_center += Vector3::Transform(objectData.m_collisionCenter * objectData.m_scale, collider.m_rotation);
        collider.m_rotation.Inverse(collider.m_inverseRotation);
        collider.m_worldBounds = CalculateWorldBounds(collider);
        collider.m_isGround = objectData.m_isGround;

        if (collider.m_halfExtents.x <= COLLISION_EPSILON
            || collider.m_halfExtents.y <= COLLISION_EPSILON
            || collider.m_halfExtents.z <= COLLISION_EPSILON)
        {
            continue;
        }

        m_colliders.push_back(collider);
    }

    m_queryVisitStamps.assign(m_colliders.size(), 0);
    m_candidateScratch.reserve(m_colliders.size());
    for (std::uint32_t colliderIndex = 0;
        colliderIndex < static_cast<std::uint32_t>(m_colliders.size());
        ++colliderIndex)
    {
        const BoundingAABB3D& bounds = m_colliders[colliderIndex].m_worldBounds;
        const int minX = ToCellCoordinate(bounds.m_min.x);
        const int minY = ToCellCoordinate(bounds.m_min.y);
        const int minZ = ToCellCoordinate(bounds.m_min.z);
        const int maxX = ToCellCoordinate(bounds.m_max.x);
        const int maxY = ToCellCoordinate(bounds.m_max.y);
        const int maxZ = ToCellCoordinate(bounds.m_max.z);
        const std::int64_t cellCount =
            static_cast<std::int64_t>(maxX - minX + 1)
            * static_cast<std::int64_t>(maxY - minY + 1)
            * static_cast<std::int64_t>(maxZ - minZ + 1);

        if (cellCount > MAX_GRID_CELLS_PER_COLLIDER)
        {
            // 巨大な形状でグリッドが膨らまないよう、毎回調べる共通候補へ分けます。
            m_globalColliderIndices.push_back(colliderIndex);
            continue;
        }

        for (int x = minX; x <= maxX; ++x)
        {
            for (int y = minY; y <= maxY; ++y)
            {
                for (int z = minZ; z <= maxZ; ++z)
                {
                    m_grid[GridCell{ x, y, z }].push_back(colliderIndex);
                }
            }
        }
    }
}

/**
 * @brief 登録済みの静的フィールド衝突情報を破棄する関数です。
 */
void StaticFieldCollision::Clear()
{
    m_colliders.clear();
    m_grid.clear();
    m_globalColliderIndices.clear();
    m_queryVisitStamps.clear();
    m_candidateScratch.clear();
    m_queryStamp = 0;
}

/**
 * @brief Capsuleを静的フィールドへ衝突させながら移動する関数です。
 * @param[in] _startPosition 移動前のCapsule中心位置です。
 * @param[in] _displacement この固定Tickで移動する量です。
 * @return 衝突解決後のCapsule中心位置を返します。
 */
Vector3 StaticFieldCollision::ResolvePlayerMovement(
    const Vector3& _startPosition,
    const Vector3& _displacement) const
{
    return ResolvePlayerMovementWithState(_startPosition, _displacement).m_position;
}

/**
 * @brief Capsuleを静的フィールドへ衝突させ、接地状態を含む結果を取得する関数です。
 * @param[in] _startPosition 移動前のCapsule中心位置です。
 * @param[in] _displacement この固定Tickで移動する量です。
 * @return 衝突解決後の位置、接地、天井接触状態を返します。
 */
PlayerMovementCollisionResult StaticFieldCollision::ResolvePlayerMovementWithState(
    const Vector3& _startPosition,
    const Vector3& _displacement,
    float _crouchStep) const
{
    PlayerMovementCollisionResult movementResult;
    movementResult.m_position = _startPosition + _displacement;
    if (m_colliders.empty())
    {
        return movementResult;
    }

    const float movementLength = _displacement.Length();
    const int subStepCount = (std::clamp)(
        static_cast<int>(std::ceil(movementLength / GetMaxMovementStep())),
        1,
        MAX_MOVEMENT_SUB_STEPS);
    const Vector3 subStep = _displacement / static_cast<float>(subStepCount);
    // 通信座標は立位の中心に統一し、実際の判定だけを足元基準で下げます。
    const float drop = PlayerBody::GetHalfHeight() - PlayerBody::HalfHeightAtStep(_crouchStep);
    Vector3 position = _startPosition - Vector3{ 0.0f, drop, 0.0f };
    const Vector3 queryEnd = position + _displacement + Vector3{ 0.0f, -GROUND_SNAP_DISTANCE, 0.0f };
    QueryCandidates(position, queryEnd, m_candidateScratch);

    for (int step = 0; step < subStepCount; ++step)
    {
        position += subStep;
        bool isWalkableSurfaceFound = false;
        bool isCeilingFound = false;
        ResolvePenetration(
            position,
            m_candidateScratch,
            isWalkableSurfaceFound,
            isCeilingFound, _crouchStep);
        movementResult.m_isGrounded |= isWalkableSurfaceFound;
        movementResult.m_isCeilingHit |= isCeilingFound;

        // 高速移動時も下り坂から浮かないよう、各サブステップで接地を補正します。
        if (_displacement.y <= 0.0f)
        {
            Vector3 snappedPosition = position + Vector3{ 0.0f, -GROUND_SNAP_DISTANCE, 0.0f };
            isWalkableSurfaceFound = false;
            isCeilingFound = false;
            ResolvePenetration(
                snappedPosition,
                m_candidateScratch,
                isWalkableSurfaceFound,
                isCeilingFound, _crouchStep);
            // 下向きの接地確認で横に押される場合は、斜面の継ぎ目で位置がずれるため採用しません。
            if (isWalkableSurfaceFound
                && std::abs(snappedPosition.x - position.x) <= COLLISION_EPSILON
                && std::abs(snappedPosition.z - position.z) <= COLLISION_EPSILON)
            {
                position = snappedPosition;
                movementResult.m_isGrounded = true;
                movementResult.m_isCeilingHit |= isCeilingFound;
            }
        }
    }

    position.y += drop;
    movementResult.m_position = position;
    return movementResult;
}

/**
 * @brief 登録済み静的Collider数を取得する関数です。
 * @return 登録済みの個数を返します。
 */
std::size_t StaticFieldCollision::GetColliderCount() const
{
    return m_colliders.size();
}

/**
 * @brief 指定移動範囲と重なる静的Collider候補を収集する関数です。
 * @param[in] _startPosition 移動開始位置です。
 * @param[in] _endPosition 移動終了位置です。
 * @param[out] _candidates Collider番号の出力先です。
 */
void StaticFieldCollision::QueryCandidates(
    const Vector3& _startPosition,
    const Vector3& _endPosition,
    std::vector<std::uint32_t>& _candidates) const
{
    _candidates.clear();
    ++m_queryStamp;
    if (m_queryStamp == 0)
    {
        // 番号が一周したら訪問記録も消し、過去の番号と取り違えないようにします。
        std::fill(m_queryVisitStamps.begin(), m_queryVisitStamps.end(), 0);
        m_queryStamp = 1;
    }

    const Vector3 capsuleExtents{
        PlayerBody::GetRadius(),
        PlayerBody::GetHalfHeight(),
        PlayerBody::GetRadius()
    };
    const Vector3 queryMin = Vector3::Min(_startPosition, _endPosition) - capsuleExtents;
    const Vector3 queryMax = Vector3::Max(_startPosition, _endPosition) + capsuleExtents;

    const auto addCandidate = [&](std::uint32_t _colliderIndex)
    {
        if (m_queryVisitStamps[_colliderIndex] == m_queryStamp)
        {
            return;
        }
        m_queryVisitStamps[_colliderIndex] = m_queryStamp;
        _candidates.push_back(_colliderIndex);
    };

    for (const std::uint32_t colliderIndex : m_globalColliderIndices)
    {
        addCandidate(colliderIndex);
    }

    const int minX = ToCellCoordinate(queryMin.x);
    const int minY = ToCellCoordinate(queryMin.y);
    const int minZ = ToCellCoordinate(queryMin.z);
    const int maxX = ToCellCoordinate(queryMax.x);
    const int maxY = ToCellCoordinate(queryMax.y);
    const int maxZ = ToCellCoordinate(queryMax.z);

    for (int x = minX; x <= maxX; ++x)
    {
        for (int y = minY; y <= maxY; ++y)
        {
            for (int z = minZ; z <= maxZ; ++z)
            {
                const auto cellIt = m_grid.find(GridCell{ x, y, z });
                if (cellIt == m_grid.end())
                {
                    continue;
                }

                for (const std::uint32_t colliderIndex : cellIt->second)
                {
                    addCandidate(colliderIndex);
                }
            }
        }
    }
}

/**
 * @brief 指定位置でのCapsuleめり込みを解消する関数です。
 * @param[in,out] _position 判定と補正を行うCapsule中心位置です。
 * @param[in] _candidates 判定対象のCollider番号です。
 * @param[out] _isWalkableSurfaceFound 登れる面へ接触した場合はtrueになります。
 * @param[out] _isCeilingFound 天井へ接触した場合はtrueになります。
 */
void StaticFieldCollision::ResolvePenetration(
    Vector3& _position,
    const std::vector<std::uint32_t>& _candidates,
    bool& _isWalkableSurfaceFound,
    bool& _isCeilingFound,
    float _crouchStep) const
{
    _isWalkableSurfaceFound = false;
    _isCeilingFound = false;
    for (int iteration = 0; iteration < MAX_PENETRATION_ITERATIONS; ++iteration)
    {
        bool isResolved = false;
        for (const std::uint32_t colliderIndex : _candidates)
        {
            CollisionResult3D result;
            if (!CheckCapsuleObb(_position, m_colliders[colliderIndex], result, _crouchStep))
            {
                continue;
            }
            if (result.m_penetration <= COLLISION_EPSILON)
            {
                continue;
            }

            Vector3 correctionNormal = result.m_normal;
            float correctionDistance = result.m_penetration;
            if (m_colliders[colliderIndex].m_isGround
                && result.m_normal.y >= WALKABLE_NORMAL_Y)
            {
                _isWalkableSurfaceFound = true;
                // 接地吸着の押し戻しを斜面法線のまま行うと横成分で滑るため、
                // 歩行可能な地面は高さ方向だけを補正します。
                correctionNormal = Vector3{ 0.0f, 1.0f, 0.0f };
                correctionDistance /= result.m_normal.y;
            }
            else if (result.m_normal.y <= -WALKABLE_NORMAL_Y)
            {
                _isCeilingFound = true;
            }
            else if (result.m_normal.y > 0.0f)
            {
                const float horizontalLength = std::sqrt(
                    result.m_normal.x * result.m_normal.x
                    + result.m_normal.z * result.m_normal.z);
                if (horizontalLength > COLLISION_EPSILON)
                {
                    correctionNormal = Vector3{
                        result.m_normal.x / horizontalLength,
                        0.0f,
                        result.m_normal.z / horizontalLength
                    };
                    correctionDistance /= horizontalLength;
                }
            }

            _position += correctionNormal * correctionDistance;
            isResolved = true;
        }

        if (!isResolved)
        {
            break;
        }
    }
}

/**
 * @brief Capsuleと回転ボックスの衝突情報を計算する関数です。
 * @param[in] _capsulePosition Capsule中心位置です。
 * @param[in] _collider 判定対象の回転ボックスです。
 * @param[out] _result 衝突結果の出力先です。
 * @return 衝突している場合はtrueを返します。
 */
bool StaticFieldCollision::CheckCapsuleObb(
    const Vector3& _capsulePosition,
    const StaticObbCollider& _collider,
    CollisionResult3D& _result,
    float _crouchStep)
{
    const float radius = PlayerBody::GetRadius();
    const float segmentHalfLength = PlayerBody::HalfHeightAtStep(_crouchStep) - radius;
    const Vector3 bottomWorld = _capsulePosition + Vector3{ 0.0f, -segmentHalfLength, 0.0f };
    const Vector3 topWorld = _capsulePosition + Vector3{ 0.0f, segmentHalfLength, 0.0f };
    const Vector3 bottomLocal = Vector3::Transform(
        bottomWorld - _collider.m_center,
        _collider.m_inverseRotation);
    const Vector3 topLocal = Vector3::Transform(
        topWorld - _collider.m_center,
        _collider.m_inverseRotation);

    Vector3 segmentPoint;
    Vector3 boxPoint;
    const float distanceSquared = ClosestPointsSegmentBox(
        bottomLocal,
        topLocal,
        _collider.m_halfExtents,
        segmentPoint,
        boxPoint);
    const float radiusSquared = radius * radius;
    if (distanceSquared >= radiusSquared)
    {
        return false;
    }

    Vector3 localNormal;
    float penetration = 0.0f;
    if (distanceSquared > COLLISION_EPSILON)
    {
        const float distance = std::sqrt(distanceSquared);
        localNormal = (segmentPoint - boxPoint) / distance;
        penetration = radius - distance;
    }
    else
    {
        // 線分が箱の内部にあると距離から法線を作れないため、最寄りの面へ押し出します。
        penetration = radius + FindNearestBoxFace(
            segmentPoint,
            _collider.m_halfExtents,
            boxPoint,
            localNormal);
    }

    _result.m_isHit = true;
    _result.m_normal = Vector3::Transform(localNormal, _collider.m_rotation);
    _result.m_normal.Normalize();
    _result.m_penetration = penetration;
    return true;
}


// 立ち上がるときに天井や壁を突き抜けないよう、押し戻す前の重なりを確認します。
bool StaticFieldCollision::OverlapsStandingBody(const Vector3& _position, bool _isStandingUp) const
{
    QueryCandidates(_position, _position, m_candidateScratch);
    for (const auto index : m_candidateScratch)
    {
        CollisionResult3D result;
        if (!CheckCapsuleObb(_position, m_colliders[index], result, 0.0f)
            || result.m_penetration <= COLLISION_EPSILON) continue;

        // 本人座標は1mm単位。しゃがみ時から同じ床や側壁に接する丸め誤差だけを除きます。
        if (_isStandingUp && result.m_penetration <= BattleProtocolContract::PositionStepOwn)
        {
            const float drop = PlayerBody::GetHalfHeight() - PlayerBody::GetHalfHeight(true);
            CollisionResult3D previous;
            if (CheckCapsuleObb(_position - Vector3{0, drop, 0}, m_colliders[index], previous, static_cast<float>(BattleProtocolContract::CrouchTicks))
                && previous.m_penetration + COLLISION_EPSILON >= result.m_penetration) continue;
        }
        return true;
    }
    return false;
}

// GoBattleと同じ上昇・前進の順に空間を確認し、実際の移動は通常のジャンプに任せます。
bool StaticFieldCollision::CanVault(const Vector3& _position, const Vector3& _move) const
{
    if (_move.LengthSquared() <= 0.0001f) return false;
    const Vector3 forward = _move * (static_cast<float>(BattleProtocolContract::VaultReach) / _move.Length());
    if (!OverlapsStandingBody(_position + forward, false)) return false;
    // 坂道の床が前方のカプセルに触れても、歩いて通れる場合は跳びません。
    const auto walk = ResolvePlayerMovementWithState(_position, forward);
    const auto error = walk.m_position - (_position + forward);
    if (std::abs(error.x) < 0.001f && std::abs(error.z) < 0.001f) return false;
    const Vector3 up{ 0.0f, static_cast<float>(BattleProtocolContract::VaultClearance), 0.0f };
    const Vector3 top = _position + up;
    const auto rise = ResolvePlayerMovementWithState(_position, up);
    if (rise.m_isCeilingHit || (rise.m_position - top).Length() > 0.001f) return false;
    const auto across = ResolvePlayerMovementWithState(top, forward);
    return (across.m_position - (top + forward)).Length() < 0.001f;
}
