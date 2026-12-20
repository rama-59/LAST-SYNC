#pragma once

/**
 * @brief 動的Objectの移動物理状態を保持します。
 */
struct KinematicMotionState3D
{
    float m_verticalVelocity = 0.0f; //!< 現在のY軸方向速度です。
    bool m_isGrounded = false; //!< 歩行可能な床へ接地している場合はtrueです。
    bool m_isInitialized = false; //!< 初回の接地確認が完了している場合はtrueです。
    bool m_isCrouching = false; //!< 縮小したカプセルで移動中です。
    bool m_isSprinting = false; //!< ダッシュ速度で移動中です。
    float m_crouchStep = 0.0f; //!< 固定更新では整数、他者の描画補間中は小数の屈伸段階です。
};
