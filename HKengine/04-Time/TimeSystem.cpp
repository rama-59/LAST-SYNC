#include "TimeSystem.h"

void TimeSystem::Initialize()
{
	m_previousTime = Clock::now();
	m_deltaTime = 0.0f;
    m_totalTime = 0.0f;
	m_accumulatedTime = 0.0f;
}

void TimeSystem::Update()
{
    const TimePoint currentTime = Clock::now();

    const std::chrono::duration<float> elapsed = currentTime - m_previousTime;
    m_previousTime = currentTime;

    m_deltaTime = elapsed.count();

    if (m_deltaTime > m_maxDeltaTime)
    {
        m_deltaTime = m_maxDeltaTime;
    }

    m_accumulatedTime += m_deltaTime;
    m_totalTime += m_deltaTime;
}

float TimeSystem::GetDeltaTime() const
{
	return m_deltaTime;
}

float TimeSystem::GetTotalTime() const
{
    return m_totalTime;
}

float TimeSystem::GetFixedDeltaTime() const
{
	return m_fixedDeltaTime;
}

// 次の固定更新までの進行割合を取得する関数
float TimeSystem::GetFixedUpdateAlpha() const
{
    if (m_fixedDeltaTime <= 0.0f)
    {
        return 0.0f;
    }

    const float alpha = m_accumulatedTime / m_fixedDeltaTime;
    // 描画補間が前後の固定更新の範囲を越えないようにします。
    if (alpha < 0.0f)
    {
        return 0.0f;
    }
    if (alpha > 1.0f)
    {
        return 1.0f;
    }
    return alpha;
}

bool TimeSystem::ShouldRunFixedUpdate() const
{
	return m_accumulatedTime >= m_fixedDeltaTime;
}

void TimeSystem::ConsumeFixedUpdate()
{
    m_accumulatedTime -= m_fixedDeltaTime;
}
