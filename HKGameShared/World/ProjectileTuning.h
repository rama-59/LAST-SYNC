#pragma once

/**
 * @brief サーバー実弾とクライアント演出で共有する弾の調整値です。
 */
namespace ProjectileTuning
{
    inline constexpr float SPEED = 700.0f; //!< 弾が1秒間に進む距離です。
    inline constexpr float MAX_DISTANCE = 300.0f; //!< 弾が進める最大距離です。
    inline constexpr float LIFETIME_SECONDS = MAX_DISTANCE / SPEED + 0.1f; //!< 最大距離へ到達するまでの表示寿命です。
}
