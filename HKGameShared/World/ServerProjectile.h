#pragma once

#include "01-Core/ClientId.h"
#include "01-Core/ObjectId.h"
#include "03-Math/Vector.h"

/**
 * @brief サーバー権威の弾道を表す軽量なワールド状態です。
 * @note 描画やGameObjectのライフサイクルを持たず、サーバーの衝突判定だけで使用します。
 */
struct ServerProjectile
{
    ObjectId m_id = INVALID_OBJECT_ID; //!< 弾のイベント識別子です。
    ClientId m_shooterClientId = INVALID_CLIENT_ID; //!< 発砲者のClientIdです。
    Vector3 m_position{}; //!< 現在の弾の位置です。
    Vector3 m_direction{}; //!< 正規化済みの弾の進行方向です。
    float m_speed = 0.0f; //!< 弾の速度です。
    float m_remainingDistance = 0.0f; //!< 残りの飛翔距離です。
    double m_referenceTick = 0.0; //!< プレイヤー履歴を参照する小数サーバーTickです。
    float m_rewindTicks = 0.0f; //!< 生成時に適用した巻き戻しTick数です。
};
