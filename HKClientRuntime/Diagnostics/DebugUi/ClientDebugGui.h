#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

class ClientRuntime;

/**
 * @brief クライアント実行状態に依存するImGuiデバッグパネルを描画するクラスです。
 */
class ClientDebugGui
{
public:
    /**
     * @brief クライアント用デバッグパネルを描画します。
     * @details 接続とプレイヤー状態を表示し、自動移動や遅延・ロス注入を操作できるようにして通信品質の記録と描画を行います。
     * @param[in,out] _clientRuntime 表示および操作対象のクライアント実行状態です。
     * @note DebugGuiSystemのBeginFrameとEndFrameの間で呼び出します。
     */
    void Render(ClientRuntime& _clientRuntime);

    void ToggleNetworkGraphs();

    static constexpr float TELEMETRY_HEIGHT = 20.0f;

    /**
     * @brief FPS・フレーム時間・通信状況を操作を妨げない数値表示で描画します。
     * @note F3のパネルとは独立して、ImGuiのBeginFrameとEndFrameの間で呼び出します。
     */
    void RenderCompactTelemetry(const ClientRuntime& _clientRuntime);

private:
    static constexpr std::size_t NETWORK_HISTORY_SAMPLE_COUNT = 300;
    bool isNetworkGraphsVisible = false;
    void RenderNetworkGraphs() const;

    /**
     * @brief クライアントの通信品質を時系列履歴へ記録します。
     * @details 0.1秒間隔でRTT・到着間隔・揺らぎ・再生遅延を保存し、直近50サンプルの受信・欠損差分からロス率を求めます。
     * @param[in] _clientRuntime 記録元のクライアント実行状態です。
     */
    void RecordClientNetworkQuality(const ClientRuntime& _clientRuntime);

    /**
     * @brief 独立した通信品質ウィンドウを描画します。
     * @details 接続状態を確認し、RTT・ロス・揺らぎ・再生遅延の現在値と履歴グラフ、累積の受信状況を表示します。
     * @param[in] _clientRuntime 表示対象のクライアント実行状態です。
     */
    void RenderClientNetworkQualityWindow(ClientRuntime& _clientRuntime);

    std::array<float, NETWORK_HISTORY_SAMPLE_COUNT> m_rttHistory{};
    std::array<float, NETWORK_HISTORY_SAMPLE_COUNT> m_snapshotIntervalHistory{};
    std::array<float, NETWORK_HISTORY_SAMPLE_COUNT> m_jitterHistory{};
    std::array<float, NETWORK_HISTORY_SAMPLE_COUNT> m_snapshotLossHistory{};
    std::array<float, NETWORK_HISTORY_SAMPLE_COUNT> m_snapshotReceivedDeltaHistory{};
    std::array<float, NETWORK_HISTORY_SAMPLE_COUNT> m_snapshotLostDeltaHistory{};
    std::array<float, NETWORK_HISTORY_SAMPLE_COUNT> m_playbackDelayHistory{};
    std::size_t m_networkHistoryOffset = 0;
    std::size_t m_networkHistoryCount = 0;
    std::uint64_t m_previousSnapshotReceivedCount = 0;
    std::uint64_t m_previousSnapshotLostCount = 0;
    float m_recentSnapshotLossPercent = 0.0f;
    bool m_hasPreviousSnapshotCounters = false;
    double m_lastNetworkSampleTimeSeconds = -1.0;
};
