#pragma once

/**
 * @brief 動作確認用に左右移動を自動で入れ続けるクライアント入力です。
 * @note デバッグパネルからON/OFFします。右へ片道時間だけ動いた後、左へ同じ時間だけ動くことを繰り返します。
 */
class ClientAutoInput
{
public:
    static constexpr float MIN_STRAFE_HALF_PERIOD_SECONDS = 0.1f; //!< 片道時間の下限です。
    static constexpr float MAX_STRAFE_HALF_PERIOD_SECONDS = 5.0f; //!< 片道時間の上限です。

    /** @brief 自動左右移動が有効か確認します。 @return 有効な場合はtrueです。 */
    // 自動入力の有効フラグを返します。
    bool IsStrafeEnabled() const;

    /**
     * @brief 自動左右移動を切り替えます。
     * @details 有効化する瞬間に経過時間を0へ戻し、指定した有効フラグを保存します。
     * @param[in] _isEnabled 有効にする場合はtrueです。有効化時は右向きの先頭から始めます。
     */
    void SetStrafeEnabled(bool _isEnabled);

    /** @brief 片道の移動時間を取得します。 @return 秒単位の片道時間です。 */
    // 左右どちらか一方向へ進む秒数を返します。
    float GetStrafeHalfPeriodSeconds() const;

    /**
     * @brief 片道の移動時間を設定します。
     * @details 有限値だけを受け付け、許可された最小・最大秒数の範囲へ制限して保存します。
     * @param[in] _seconds 秒単位の片道時間です。上下限へ丸め、非有限値は無視します。
     */
    void SetStrafeHalfPeriodSeconds(float _seconds);

    /**
     * @brief 経過時間を進めて現在の左右入力を返します。
     * @details 有効時は経過時間を往復周期内へ折り返して前半に+1、後半に-1を返し、無効時は0を返します。
     * @param[in] _deltaTime 前回呼び出しからの経過秒数です。
     * @return 右は1、左は-1、無効時は0です。
     */
    float UpdateStrafe(float _deltaTime);

private:
    bool m_isStrafeEnabled = false; //!< 自動左右移動が有効ならtrueです。
    float m_strafeHalfPeriodSeconds = 1.0f; //!< 片道の移動時間です。
    float m_strafeElapsedSeconds = 0.0f; //!< 往復周期内の経過時間です。
};
