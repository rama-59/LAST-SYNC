#pragma once

#include <cstdint>
#include <vector>

#include "01-Core/ClientId.h"
#include "03-Math/Vector.h"
#include "PlayerHistory.h"

/**
 * @brief プレイヤー1人分のラグ補償用ヒットボックスです。
 */
struct Hitbox
{
    Vector3 m_center{}; //!< ヒットボックス中心座標です。
    Vector3 m_halfExtents{}; //!< 各軸の半サイズです。
    float m_damageScale = 1.0f; //!< 将来の部位別ダメージ倍率です。
};

/**
 * @brief 履歴上のプレイヤーへ命中した情報です。
 */
struct LagCompensationHit
{
    bool m_isHit = false; //!< プレイヤーへ命中した場合はtrueです。
    float m_distance = 0.0f; //!< Ray原点から命中位置までの距離です。
    Vector3 m_point{}; //!< Ray上の命中位置です。
    ClientId m_targetClientId = INVALID_CLIENT_ID; //!< 命中したプレイヤーのIDです。
};

/**
 * @brief 履歴プレイヤーに対するラグ補償判定の純粋関数を提供します。
 */
namespace LagCompensation
{
    inline constexpr float SERVER_TICK_RATE = 60.0f;

    /**
     * @brief 履歴サンプルからこのTickのヒットボックス一覧を作ります。
     * @details 出力を空にし、履歴位置を中心にPlayerBodyの寸法を持つヒットボックスを1つ追加します。
     * @param[in] _sample 復元元の履歴サンプルです。
     * @param[out] _outHitboxes 生成したヒットボックスの出力先です。
     */
    void BuildHitboxes(
        const PlayerHistorySample& _sample,
        std::vector<Hitbox>& _outHitboxes);

    /**
     * @brief クライアント申告の巻き戻し量を有限値かつ上限内へ制限します。
     * @details 申告値や上限が不正なら0、それ以外は申告値と上限の小さい方を返します。
     * @param[in] _requestedTicks クライアントが申告した巻き戻しTick数です。
     * @param[in] _maxRewindTicks サーバーが許可する最大巻き戻しTick数です。
     * @return 検証後の巻き戻しTick数を返します。
     */
    float ClampRewindTicks(
        float _requestedTicks,
        float _maxRewindTicks);

    /**
     * @brief 履歴上の全プレイヤーへ掃引Rayを判定します。
     * @details 射手と死亡者を除き、指定Tickの履歴から弾半径分広げたヒットボックスを作り、最短の命中を返します。
     * @param[in] _origin Rayのワールド原点です。
     * @param[in] _direction Rayの進行方向です。
     * @param[in] _maxDistance 判定する最大距離です。
     * @param[in] _history 参照するプレイヤー位置履歴です。
     * @param[in] _referenceTick 判定対象の小数サーバーTickです。
     * @param[in] _shooterClientId 判定から除外する発砲者IDです。
     * @param[in] _sweepRadius 弾の掃引半径です。
     * @return 最も近い履歴プレイヤーの命中情報を返します。
     */
    LagCompensationHit RaycastPlayers(
        const Vector3& _origin,
        const Vector3& _direction,
        float _maxDistance,
        const PlayerHistory& _history,
        double _referenceTick,
        ClientId _shooterClientId,
        float _sweepRadius = 0.0f);
}
