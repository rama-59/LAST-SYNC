#pragma once

#include <cstdint>

#include "01-Core/ClientId.h"
#include "06-World/KinematicMotionState3D.h"
#include "AmmoTuning.h"

/**
 * @brief プレイヤーの生存状態を表します。
 */
enum class PLAYER_LIFE_STATE : std::uint8_t
{
    ALIVE = 0, //!< 生存中です。
    DEAD = 1   //!< 死亡中です。
};

/** @brief Player移動状態に使用する汎用移動物理状態です。 */
using PlayerMotionState = KinematicMotionState3D;

/**
 * @brief サーバーが正式値として管理するプレイヤー固有状態です。
 */
struct PlayerState
{
    static constexpr std::uint16_t MAX_HP = 100; //!< プレイヤーの最大HPです。

    ClientId m_clientIdValue = INVALID_CLIENT_ID; //!< この状態を所有するクライアントIDです。
    float m_aimYawDegrees = 0.0f; //!< サーバーが受理した最新の照準Yaw角度です。
    float m_aimPitchDegrees = 0.0f; //!< サーバーが受理した最新の照準Pitch角度です。
    std::uint16_t m_hp = MAX_HP; //!< 現在のHPです。
    PLAYER_LIFE_STATE m_lifeState = PLAYER_LIFE_STATE::ALIVE; //!< 現在の生存状態です。
    std::uint32_t m_respawnAtTick = 0; //!< 復活するサーバー固定Tickです。
    std::uint32_t m_nextFireAllowedTick = 0; //!< 次に射撃を許可するサーバー固定Tickです。
    std::uint16_t m_currentAmmo = AmmoTuning::MAGAZINE_SIZE; //!< 現在マガジンに残っている弾数です。
    bool m_isReloading = false; //!< リロード処理中の場合はtrueです。
    bool m_isAiming = false; //!< ADS（照準）状態の場合はtrueです。
    std::uint32_t m_reloadCompleteAtTick = 0; //!< リロードが完了するサーバー固定Tickです。
    std::uint16_t m_killCount = 0; //!< 他プレイヤーを倒した回数です。
    std::uint16_t m_deathCount = 0; //!< 死亡した回数です。
    bool m_isMatchWinner = false; //!< 試合終了時に最多キルの勝者である場合はtrueです。
};

