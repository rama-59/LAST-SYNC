#include "LagCompensation.h"

#include <algorithm>
#include <cmath>

#include "09-Collision/CollisionPrimitive3D.h"
#include "HKGameShared/Physics/PlayerBody.h"

namespace
{
    constexpr float DIRECTION_EPSILON = 0.000001f;

    /**
     * @brief 正規化済みRayとAABBの交差距離を計算します。
     * @details 各軸の進入・退出距離を重ね合わせ、平行軸で範囲外または交差区間が空なら非命中とします。
     * @param[in] _origin Rayの原点です。
     * @param[in] _direction 正規化済みのRay方向です。
     * @param[in] _bounds 判定対象のAABB最小最大座標です。
     * @param[in] _maxDistance 許可する最大距離です。
     * @param[out] _distance 入口までの距離です。
     * @return 交差した場合はtrueを返します。
     */
    bool IntersectRayAabb(
        const Vector3& _origin,
        const Vector3& _direction,
        const BoundingAABB3D& _bounds,
        float _maxDistance,
        float& _distance)
    {
        float nearDistance = 0.0f;
        float farDistance = _maxDistance;
        const float origins[] = { _origin.x, _origin.y, _origin.z };
        const float directions[] = { _direction.x, _direction.y, _direction.z };
        const float minimums[] = { _bounds.m_min.x, _bounds.m_min.y, _bounds.m_min.z };
        const float maximums[] = { _bounds.m_max.x, _bounds.m_max.y, _bounds.m_max.z };

        // X・Y・Z各軸の箱内にいる距離区間を重ね合わせ、全軸に共通する交差区間を求めます。
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            // 軸に平行なRayは境界を横切れないため、原点がその軸の範囲外なら直ちに非命中とします。
            if (std::abs(directions[axis]) <= DIRECTION_EPSILON)
            {
                if (origins[axis] < minimums[axis]
                    || origins[axis] > maximums[axis])
                {
                    return false;
                }
                continue;
            }

            // 2つの境界までの距離を近い順にそろえ、共通区間が空になった時点で判定を終えます。
            float first = (minimums[axis] - origins[axis]) / directions[axis];
            float second = (maximums[axis] - origins[axis]) / directions[axis];
            if (first > second)
            {
                std::swap(first, second);
            }
            nearDistance = (std::max)(nearDistance, first);
            farDistance = (std::min)(farDistance, second);
            if (nearDistance > farDistance)
            {
                return false;
            }
        }

        _distance = nearDistance;
        return _distance <= _maxDistance;
    }
}

// 履歴上のプレイヤー当たり判定を作る関数
// 出力を空にし、履歴位置を中心にPlayerBodyの寸法を持つヒットボックスを1つ追加します。
void LagCompensation::BuildHitboxes(
    const PlayerHistorySample& _sample,
    std::vector<Hitbox>& _outHitboxes)
{
    _outHitboxes.clear();
    _outHitboxes.push_back(Hitbox{
        _sample.m_position + Vector3{ 0.0f, PlayerBody::HalfHeightAtStep(_sample.m_crouchStep) - PlayerBody::GetHalfHeight(), 0.0f },
        Vector3{
            PlayerBody::GetRadius(),
            PlayerBody::HalfHeightAtStep(_sample.m_crouchStep),
            PlayerBody::GetRadius()
        },
        1.0f
    });
}

// クライアント申告の巻き戻し量を制限する関数
// 申告値や上限が不正なら0、それ以外は申告値と上限の小さい方を返します。
float LagCompensation::ClampRewindTicks(
    float _requestedTicks,
    float _maxRewindTicks)
{
    if (!std::isfinite(_requestedTicks) || _requestedTicks < 0.0f)
    {
        return 0.0f;
    }
    if (!std::isfinite(_maxRewindTicks) || _maxRewindTicks <= 0.0f)
    {
        return 0.0f;
    }
    return (std::min)(_requestedTicks, _maxRewindTicks);
}

// 過去時刻のプレイヤーに弾が当たるか判定する関数
// 射手と死亡者を除き、指定Tickの履歴から弾半径分広げたヒットボックスを作り、最短の命中を返します。
LagCompensationHit LagCompensation::RaycastPlayers(
    const Vector3& _origin,
    const Vector3& _direction,
    float _maxDistance,
    const PlayerHistory& _history,
    double _referenceTick,
    ClientId _shooterClientId,
    float _sweepRadius)
{
    LagCompensationHit closestHit;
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
        || !std::isfinite(_referenceTick))
    {
        return closestHit;
    }

    // 方向を単位ベクトルへそろえ、交差パラメータをワールド上の距離として比較できるようにします。
    Vector3 normalizedDirection = _direction;
    normalizedDirection.Normalize();
    for (ClientId clientId : _history.GetClientIds())
    {
        if (clientId == _shooterClientId)
        {
            continue;
        }

        // 射手を除く各プレイヤーを指定した過去Tickへ復元し、その時刻に生存している対象だけを判定します。
        PlayerHistorySample sample;
        if (!_history.SampleAt(clientId, _referenceTick, sample))
        {
            continue;
        }
        if (!sample.m_isAlive)
        {
            continue;
        }

        std::vector<Hitbox> hitboxes;
        BuildHitboxes(sample, hitboxes);
        for (const Hitbox& hitbox : hitboxes)
        {
            // 弾の半径だけ箱を広げ、太さのある弾の移動を中心線と箱の交差として扱います。
            const Vector3 halfExtents{
                hitbox.m_halfExtents.x + _sweepRadius,
                hitbox.m_halfExtents.y + _sweepRadius,
                hitbox.m_halfExtents.z + _sweepRadius
            };
            const BoundingAABB3D bounds{
                hitbox.m_center - halfExtents,
                hitbox.m_center + halfExtents
            };
            float distance = 0.0f;
            if (!IntersectRayAabb(
                    _origin,
                    normalizedDirection,
                    bounds,
                    _maxDistance,
                    distance))
            {
                continue;
            }

            // 複数のプレイヤーや部位に交差した場合は、発射点から最も近い命中だけを結果に残します。
            if (closestHit.m_isHit && distance >= closestHit.m_distance)
            {
                continue;
            }
            closestHit.m_isHit = true;
            closestHit.m_distance = distance;
            closestHit.m_point = _origin + normalizedDirection * distance;
            closestHit.m_targetClientId = clientId;
        }
    }

    return closestHit;
}
