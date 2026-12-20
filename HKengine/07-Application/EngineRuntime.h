#pragma once

#include "04-Time/TimeSystem.h"

/**
 * @brief Client/Server共通の実行ループを管理する基底クラスです。
 */
class EngineRuntime
{
public:
    /**
     * @brief EngineRuntimeを破棄します。
     */
    virtual ~EngineRuntime() = default;

    /**
     * @brief Runtimeを初期化します。
     * @return 初期化に成功した場合はtrueを返します。
     */
    bool Initialize();

    /**
     * @brief Runtimeのメインループを実行します。
     */
    void Run();

    /**
     * @brief Runtimeを終了処理します。
     */
    void Shutdown();

    /**
     * @brief Runtimeが実行中かを確認します。
     * @return 実行中ならtrueを返します。
     */
    bool IsRunning() const;

    /**
     * @brief TimeSystemを取得します。
     * @return TimeSystemへの参照を返します。
     */
    TimeSystem& GetTimeSystem();

    /**
     * @brief TimeSystemを読み取り専用で取得します。
     * @return TimeSystemへの読み取り専用参照を返します。
     */
    const TimeSystem& GetTimeSystem() const;

protected:
    /**
     * @brief 派生Runtime固有の初期化を行います。
     * @return 初期化に成功した場合はtrueを返します。
     */
    virtual bool OnInitialize();

    /**
     * @brief 派生Runtime固有の1フレーム処理を行います。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     */
    virtual void OnTick(float _deltaTime) = 0;

    /**
     * @brief 派生Runtime固有の終了処理を行います。
     */
    virtual void OnShutdown();

    /**
     * @brief Runtime停止をリクエストします。
     */
    void RequestQuit();

private:
    TimeSystem m_timeSystem;
    bool m_isInitialized = false;
    bool m_isRunning = false;
};
