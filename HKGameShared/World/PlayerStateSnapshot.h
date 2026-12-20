#pragma once

#include <cstdint>

#include "01-Core/ClientId.h"
#include "01-Core/ObjectId.h"
#include "PlayerState.h"
#include "06-World/Transform.h"

/**
 * @brief プレイヤーの位置、対戦状態、予測補正状態を保存する構造体です。
 */
struct PlayerStateSnapshot
{
    ClientId m_clientIdValue = INVALID_CLIENT_ID; //!< プレイヤーを所有するクライアントIDです。
    ObjectId m_objectIdValue = INVALID_OBJECT_ID; //!< サーバー側のプレイヤーObjectIdです。
    Vector3 m_position{}; //!< サーバーで確定したワールド位置です。
    float m_aimYawDegrees = 0.0f; //!< サーバーで確定した照準Yaw角度です。
    float m_aimPitchDegrees = 0.0f; //!< サーバーで確定した照準Pitch角度です。
    std::uint16_t m_hp = PlayerState::MAX_HP; //!< 現在のHPです。
    PLAYER_LIFE_STATE m_lifeState = PLAYER_LIFE_STATE::ALIVE; //!< 現在の生存状態です。
    std::uint32_t m_respawnRemainingMilliseconds = 0; //!< 復活までの残り時間です。
    std::uint16_t m_currentAmmo = AmmoTuning::MAGAZINE_SIZE; //!< サーバーで確定した現在弾数です。
    bool m_isReloading = false; //!< サーバーでリロード中の場合はtrueです。
    std::uint32_t m_reloadRemainingMilliseconds = 0; //!< リロード完了までの残り時間です。
    bool m_isAiming = false; //!< サーバーでADS中の場合はtrueです。
    std::uint16_t m_killCount = 0; //!< 他プレイヤーを倒した回数です。
    std::uint16_t m_deathCount = 0; //!< 死亡した回数です。
    bool m_isMatchWinner = false; //!< 試合終了時の勝者である場合はtrueです。
    std::uint32_t m_lastProcessedCommandSequence = 0; //!< サーバーが処理済みの最終入力番号です。
    float m_verticalVelocity = 0.0f; //!< サーバーで確定したY軸方向速度です。
    bool m_isGrounded = false; //!< サーバーで歩行可能な床へ接地している場合はtrueです。
    bool m_isCrouching = false; //!< 縮小したカプセルで移動中です。
    bool m_isSprinting = false; //!< ダッシュ速度で移動中です。
    std::uint8_t m_crouchStep = 0; //!< サーバーで確定した屈伸の段階です。
};

