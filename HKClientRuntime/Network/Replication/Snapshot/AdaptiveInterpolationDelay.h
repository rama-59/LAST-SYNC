#pragma once

// 【他プレイヤーの補間遅延を通信状態に合わせて決める】
// 補間遅延が短いほど相手の表示は現在に近づきますが、Snapshotの到着が揺れると次のSnapshotが間に合わず外挿になります。
// 送信間隔を重ねて加算せず、揺らぎと1 Tick分の余裕から40～200msの範囲で目標を決めます。
// 揺れに気付いたら速く伸ばし(0.25秒程度)、安定したら数秒かけて縮めるので、遅延が細かく上下し続けることはありません。

#include <algorithm>
#include <cmath>

/**
 * @brief Snapshot到着の揺らぎから、他プレイヤーの補間遅延を自動調整するクラスです。
 * @details 状態は現在の遅延だけです。再生位置の追従はSnapshotApplierが再生速度の微調整で行います。
 */
class AdaptiveInterpolationDelay
{
public:
    static constexpr float MIN_DELAY_SECONDS = 0.040f; //!< 自動調整で許す最小遅延です。
    static constexpr float MAX_DELAY_SECONDS = 0.2f; //!< 自動調整で許す最大遅延です。サーバーの巻き戻し上限250msに通信遅延分の余裕を残します。
    static constexpr float JITTER_MULTIPLIER = 3.0f; //!< 平滑化した揺らぎ(平均絶対偏差)に掛ける係数です。
    static constexpr float SAFETY_MARGIN_SECONDS = 1.0f / 60.0f; //!< 1 Tick分の安全余裕です。
    static constexpr float RISE_TIME_SECONDS = 0.25f; //!< 遅延を伸ばすときの追従時間です。
    static constexpr float FALL_TIME_SECONDS = 4.0f; //!< 遅延を縮めるときの追従時間です。

    /**
     * @brief 到着の揺らぎから目標遅延を計算します。
     * @param[in] _jitterSeconds 平滑化したSnapshot到着間隔の揺らぎです。
     * @return 最小・最大遅延の範囲に収めた目標遅延です。入力が不正なら最大遅延を返します。
     */
    static float ComputeTargetSeconds(float _jitterSeconds)
    {
        if (!std::isfinite(_jitterSeconds) || _jitterSeconds < 0.0f)
        {
            return MAX_DELAY_SECONDS;
        }
        const float target = _jitterSeconds * JITTER_MULTIPLIER + SAFETY_MARGIN_SECONDS;
        return (std::clamp)(target, MIN_DELAY_SECONDS, MAX_DELAY_SECONDS);
    }

    /**
     * @brief 現在の遅延を指定値から始め直します。
     * @param[in] _initialDelaySeconds 開始値です。通常はサーバー設定の補間遅延です。
     */
    void Reset(float _initialDelaySeconds)
    {
        if (!std::isfinite(_initialDelaySeconds))
        {
            _initialDelaySeconds = MAX_DELAY_SECONDS;
        }
        m_delaySeconds = (std::clamp)(_initialDelaySeconds, MIN_DELAY_SECONDS, MAX_DELAY_SECONDS);
        m_targetSeconds = m_delaySeconds;
    }

    /**
     * @brief 最新の通信統計で目標を求め、現在の遅延を目標へ近づけます。
     * @param[in] _jitterSeconds 平滑化したSnapshot到着間隔の揺らぎです。
     * @param[in] _deltaTime 前回更新からの経過時間です。不正値なら何もしません。
     */
    void Update(float _jitterSeconds, float _deltaTime)
    {
        if (!std::isfinite(_deltaTime) || _deltaTime <= 0.0f)
        {
            return;
        }
        m_targetSeconds = ComputeTargetSeconds(_jitterSeconds);
        // 外挿が増える方向(伸ばす)は速く、表示が現在へ近づく方向(縮める)はゆっくり追従します。
        float timeConstant = FALL_TIME_SECONDS;
        if (m_targetSeconds > m_delaySeconds)
        {
            timeConstant = RISE_TIME_SECONDS;
        }
        const float blend = (std::min)(1.0f, _deltaTime / timeConstant);
        m_delaySeconds += (m_targetSeconds - m_delaySeconds) * blend;
    }

    /**
     * @brief 現在の補間遅延を取得します。
     * @return 現在の補間遅延(秒)です。
     */
    float GetDelaySeconds() const { return m_delaySeconds; }

    /**
     * @brief 直近に計算した目標遅延を取得します。
     * @return 目標遅延(秒)です。
     */
    float GetTargetSeconds() const { return m_targetSeconds; }

private:
    float m_delaySeconds = 0.1f; //!< 現在使用している補間遅延です。
    float m_targetSeconds = 0.1f; //!< 直近の通信統計から求めた目標遅延です。
};
