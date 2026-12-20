#pragma once
#include <cstdint>

#include "01-Core/ClientId.h"
#include "HKGameShared/World/AmmoTuning.h"

/**
 * @brief プレイヤー入力を1ティック分のコマンドとして表す構造体です。
 */
struct PlayerCommand
{
    ClientId m_clientId = INVALID_CLIENT_ID; //!< コマンドを送信したクライアントIDです。
    std::uint32_t m_commandSequence = 0; //!< クライアント内で増加する入力コマンドの通し番号です。
	std::uint32_t m_tick = 0; //!< Ping/Pong同期から推定した発行時点のサーバーTickです。

	float m_moveX = 0.0f; //!< プレイヤー移動方向のX成分です。
	float m_moveY = 0.0f; //!< プレイヤー移動方向のY成分です。
	float m_moveZ = 0.0f; //!< プレイヤー移動方向のZ成分です。
	float m_aimYawDegrees = 0.0f; //!< プレイヤー照準のY軸角度です。
	float m_aimPitchDegrees = 0.0f; //!< プレイヤー照準の上下角度です。

	bool m_jump = false; //!< ジャンプ入力がある場合はtrueです。
	bool m_attack = false; //!< 攻撃入力がある場合はtrueです。
	bool m_reload = false; //!< 手動リロード入力がある場合はtrueです。
    bool m_aim = false; //!< ADS（照準）入力を保持している場合はtrueです。
    float m_viewDelayTicks = 0.0f; //!< 発砲時にリモートを描画していたTickとの差分です。
    std::uint8_t m_matchInputEpoch = 0; //!< 試合制御操作で更新される入力世代です。
    bool m_crouch = false; //!< しゃがみ入力です。
    bool m_sprint = false; //!< ダッシュ入力です。

    /** @brief リロード開始Tickと継続中は照準表示と移動の減速を同時に解除します。 */
    void ResolveAim(bool _isReloading, std::uint16_t _ammo, bool _canReload)
    {
        if (_isReloading || (_canReload && ((m_reload && _ammo < AmmoTuning::MAGAZINE_SIZE)
            || (m_attack && _ammo == 0)))) m_aim = false;
    }

    /** @brief しゃがみ優先で、移動中のダッシュ要求のみを返します。 */
    bool WantsSprint() const
    {
        return m_sprint && !m_crouch && (m_moveX * m_moveX + m_moveZ * m_moveZ > 0.0001f);
    }
};
