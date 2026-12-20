#include "EngineRuntime.h"

bool EngineRuntime::Initialize()
{
    if (m_isInitialized)
    {
        return true;
    }

    m_timeSystem.Initialize();

    if (!OnInitialize())
    {
        m_isRunning = false;
        return false;
    }

    m_isInitialized = true;
    m_isRunning = true;

    return true;
}

void EngineRuntime::Run()
{
    bool isReady = m_isInitialized;
    if (!isReady)
    {
        isReady = Initialize();
    }
    if (!isReady)
    {
        return;
    }

    while (m_isRunning)
    {
        m_timeSystem.Update();
        OnTick(m_timeSystem.GetDeltaTime());
    }

    Shutdown();
}

void EngineRuntime::Shutdown()
{
    if (!m_isInitialized)
    {
        return;
    }

    OnShutdown();
    m_isRunning = false;
    m_isInitialized = false;
}

bool EngineRuntime::IsRunning() const
{
    return m_isRunning;
}

TimeSystem& EngineRuntime::GetTimeSystem()
{
    return m_timeSystem;
}

const TimeSystem& EngineRuntime::GetTimeSystem() const
{
    return m_timeSystem;
}

bool EngineRuntime::OnInitialize()
{
    return true;
}

void EngineRuntime::OnShutdown()
{}

void EngineRuntime::RequestQuit()
{
    m_isRunning = false;
}
