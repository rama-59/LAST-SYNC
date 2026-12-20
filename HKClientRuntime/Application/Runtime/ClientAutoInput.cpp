#include "HKClientRuntime/Application/Runtime/ClientAutoInput.h"

#include <algorithm>
#include <cmath>

// 通信確認用の自動左右移動が有効か調べる関数
// 自動入力の有効フラグを返します。
bool ClientAutoInput::IsStrafeEnabled() const
{
    return m_isStrafeEnabled;
}

// 通信確認用の自動左右移動を切り替える関数
// 有効化する瞬間に経過時間を0へ戻し、指定した有効フラグを保存します。
void ClientAutoInput::SetStrafeEnabled(bool _isEnabled)
{
    if (_isEnabled && !m_isStrafeEnabled)
    {
        m_strafeElapsedSeconds = 0.0f;
    }
    m_isStrafeEnabled = _isEnabled;
}

// 自動移動が折り返す間隔を取得する関数
// 左右どちらか一方向へ進む秒数を返します。
float ClientAutoInput::GetStrafeHalfPeriodSeconds() const
{
    return m_strafeHalfPeriodSeconds;
}

// 自動移動の折り返し間隔を設定する関数
// 有限値だけを受け付け、許可された最小・最大秒数の範囲へ制限して保存します。
void ClientAutoInput::SetStrafeHalfPeriodSeconds(float _seconds)
{
    if (!std::isfinite(_seconds))
    {
        return;
    }
    m_strafeHalfPeriodSeconds = std::clamp(
        _seconds, MIN_STRAFE_HALF_PERIOD_SECONDS, MAX_STRAFE_HALF_PERIOD_SECONDS);
}

// 通信確認用の左右入力を生成する関数
// 有効時は経過時間を往復周期内へ折り返して前半に+1、後半に-1を返し、無効時は0を返します。
float ClientAutoInput::UpdateStrafe(float _deltaTime)
{
    if (!m_isStrafeEnabled)
    {
        return 0.0f;
    }

    const float period = m_strafeHalfPeriodSeconds * 2.0f;
    if (std::isfinite(_deltaTime) && _deltaTime > 0.0f)
    {
        m_strafeElapsedSeconds = std::fmod(m_strafeElapsedSeconds + _deltaTime, period);
    }
    // 片道時間を変えた直後に周期外へ出ていても、次の判定で必ず周期内へ戻します。
    if (m_strafeElapsedSeconds >= period)
    {
        m_strafeElapsedSeconds = std::fmod(m_strafeElapsedSeconds, period);
    }
    if (m_strafeElapsedSeconds < m_strafeHalfPeriodSeconds)
    {
        return 1.0f;
    }
    return -1.0f;
}
