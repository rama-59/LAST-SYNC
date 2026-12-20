#pragma once
#include <chrono>

/**
 * @brief フレーム時間と固定更新時間を管理するクラスです。
 */
class TimeSystem
{
public:
	/**
	 * @brief TimeSystemを生成します。
	 */
	TimeSystem() = default;

	/**
	 * @brief TimeSystemを破棄します。
	 */
	~TimeSystem() = default;

	/**
	 * @brief 時間管理の初期状態を設定します。
	 */
	void Initialize();

	/**
	 * @brief 現在時刻からデルタタイムと累積時間を更新します。
	 */
	void Update();

	/**
	 * @brief 前回フレームからの経過時間を取得します。
	 * @return デルタタイムを秒単位で返します。
	 */
	float GetDeltaTime() const;

	/**
	 * @brief ゲーム開始からの経過時間を取得します。
	 * @return 合計経過時間を秒単位で返します。
	 */
	float GetTotalTime() const;

	/**
	 * @brief 固定更新の時間間隔を取得します。
	 * @return 固定デルタタイムを秒単位で返します。
	 */
	float GetFixedDeltaTime() const;

	/**
	 * @brief 次の固定更新までの進行割合を取得します。
	 * @return 0以上1以下の描画補間割合を返します。
	 */
	float GetFixedUpdateAlpha() const;

	/**
	 * @brief FixedUpdateを実行できるだけの時間が蓄積されているかを判定します。
	 * @return FixedUpdateを実行するべきならtrueを返します。
	 */
	bool ShouldRunFixedUpdate() const;

	/**
	 * @brief FixedUpdateを1回実行した分の蓄積時間を消費します。
	 */
	void ConsumeFixedUpdate() ;
private:
	/**
	 * @brief 高精度クロック型です。
	 */
	using Clock = std::chrono::high_resolution_clock;

	/**
	 * @brief クロック上の時刻型です。
	 */
	using TimePoint = Clock::time_point;

	TimePoint m_previousTime{}; //!< 前回フレームの時刻です。

	float m_deltaTime = 0.0f; //!< 前回フレームからの経過時間です。
	float m_fixedDeltaTime = 1.0f / 60.0f; //!< FixedUpdateの実行間隔です。
	float m_totalTime = 0.0f; //!< ゲーム開始からの経過時間です。

	float m_accumulatedTime = 0.0f; //!< FixedUpdate実行用に蓄積した時間です。
	float m_maxDeltaTime = 0.25f; //!< 1フレームで扱う最大デルタタイムです。

};

