#include "ClientDebugGui.h"
#include "HKengine/12-Network/Address/SocketAddressUtility.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include "99-ThirdParty/Include/imgui/imgui.h"
#include "HKClientRuntime/Network/Connection/ClientConnection.h"
#include "HKClientRuntime/Network/Connection/NetworkQuality.h"
#include "HKClientRuntime/Network/Replication/Snapshot/SnapshotApplier.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKGameShared/World/AmmoTuning.h"
#include "HKGameShared/World/MatchTuning.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKengine/02-Debug/DebugGuiSystem.h"
#include "HKengine/06-World/GameObject.h"
#include "HKengine/12-Network/LossyTransport.h"
#include "HKengine/12-Network/Reliable/ReliableTransport.h"

namespace
{
constexpr double NETWORK_HISTORY_SAMPLE_INTERVAL_SECONDS = 0.1;
constexpr float SERVER_TICK_MILLISECONDS = 1000.0f / 60.0f;

void DrawInterestRangePreview(const ClientRuntime& _clientRuntime)
{
    const float interestRadius = _clientRuntime.GetInterestRadius();
    const float outerRadius = interestRadius + _clientRuntime.GetInterestHysteresis();
    if (outerRadius <= 0.0f)
    {
        return;
    }

    // 一人称ではワールド上の大きな円が画面外へ出るため、同じ範囲を真上から確認します。
    constexpr float PREVIEW_SIZE = 220.0f;
    constexpr float PREVIEW_RADIUS = 100.0f;
    const ImVec2 previewOrigin = ImGui::GetCursorScreenPos();
    const ImVec2 previewEnd{previewOrigin.x + PREVIEW_SIZE, previewOrigin.y + PREVIEW_SIZE};
    const ImVec2 previewCenter{previewOrigin.x + PREVIEW_SIZE * 0.5f,
        previewOrigin.y + PREVIEW_SIZE * 0.5f};
    ImGui::Dummy(ImVec2(PREVIEW_SIZE, PREVIEW_SIZE));
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->PushClipRect(previewOrigin, previewEnd, true);
    drawList->AddRectFilled(previewOrigin, previewEnd, IM_COL32(18, 23, 31, 230), 4.0f);
    drawList->AddCircle(previewCenter, PREVIEW_RADIUS, IM_COL32(245, 185, 65, 255), 64, 2.0f);
    drawList->AddCircle(previewCenter, PREVIEW_RADIUS * interestRadius / outerRadius,
        IM_COL32(80, 220, 130, 255), 64, 2.0f);

    ClientId localClientId = INVALID_CLIENT_ID;
    const ClientConnection* connection = _clientRuntime.GetConnection();
    if (connection != nullptr)
    {
        localClientId = connection->GetClientId();
    }
    const Vector3 interestCenter = _clientRuntime.GetInterestCenter();
    const float previewScale = PREVIEW_RADIUS / outerRadius;
    _clientRuntime.GetWorld().ForEachObject(
        [drawList, previewCenter, previewScale, interestCenter, localClientId](const GameObject& _object)
        {
            if (_object.IsDestroyRequested())
            {
                return;
            }
            const PlayerState* playerState = GetPlayerState(_object);
            if (playerState == nullptr)
            {
                return;
            }
            if (playerState->m_clientIdValue == localClientId)
            {
                return;
            }

            // 全体スコア一覧ではなく、実際に同期されているプレイヤーだけを赤点で描きます。
            const Vector3& position = _object.GetTransform().m_position;
            const ImVec2 marker{
                previewCenter.x + (position.x - interestCenter.x) * previewScale,
                previewCenter.y - (position.z - interestCenter.z) * previewScale};
            drawList->AddCircleFilled(marker, 3.5f, IM_COL32(245, 90, 90, 255));
        });
    drawList->AddCircleFilled(previewCenter, 4.0f, IM_COL32(85, 165, 255, 255));
    drawList->PopClipRect();
    ImGui::TextColored(ImVec4(0.31f, 0.86f, 0.51f, 1.0f), "緑: 同期開始 %.1f m", interestRadius);
    ImGui::TextColored(ImVec4(0.96f, 0.73f, 0.25f, 1.0f), "黄: 同期解除 %.1f m", outerRadius);
    ImGui::TextDisabled("青: サーバーの中心 / 赤: 同期中の相手");
    ImGui::TextDisabled("上: +Z / 右: +X");
}

/** @brief 確定した接続先の表示文字列から、実際のIP方式を判定します。 */
const char* GetConfirmedAddressFamily(const std::string& _endpointLabel)
{
    if (_endpointLabel.empty())
    {
        return "未確定";
    }

    // ラベル末尾の注記ではなく、採用された数値IPを調べます。
    std::string host;
    if (_endpointLabel.front() == '[')
    {
        const std::size_t closingBracket = _endpointLabel.find(']');
        if (closingBracket == std::string::npos)
        {
            return "不明";
        }
        host = _endpointLabel.substr(1, closingBracket - 1);
    }
    else
    {
        const std::size_t portSeparator = _endpointLabel.find(':');
        if (portSeparator == std::string::npos)
        {
            return "不明";
        }
        host = _endpointLabel.substr(0, portSeparator);
    }

    sockaddr_in6 address{};
    if (!CreateSocketAddress(NetworkEndpoint{ host, 0 }, address))
    {
        return "不明";
    }
    // IPv6ソケットで受けたIPv4も、通信方式としてはIPv4です。
    if (IN6_IS_ADDR_V4MAPPED(&address.sin6_addr))
    {
        return "IPv4";
    }
    return "IPv6";
}

struct NetworkShowcasePreset
{
    const char *m_id;
    const char *m_label;
    int m_roundTripDelayMilliseconds;
    float m_uploadDropRate;
    const char *m_description;
};
constexpr std::array<NetworkShowcasePreset, 4> NETWORK_SHOWCASE_PRESETS{
    NetworkShowcasePreset{"Local", "ローカル", 0, 0.0f, "人工的な遅延やロスを加えない基準値です。"},
    NetworkShowcasePreset{"GoodWifi", "良好なWi-Fi", 40, 0.005f,
                          "低遅延で、アップロードに0.5%の注入ロスがあります。"},
    NetworkShowcasePreset{"Mobile", "モバイル回線", 100, 0.02f,
                          "中程度の遅延で、アップロードに2%の注入ロスがあります。"},
    NetworkShowcasePreset{"PoorNetwork", "低品質な通信", 250, 0.10f,
                          "高遅延で、アップロードに10%の注入ロスがあります。"}};

/** @brief 数値カードを描画します。 */
// 表の次の列へ進み、高さ62の領域に項目名と値を描画します。
void DrawMetricCard(const char *_id, const char *_label, const char *_value)
{
    ImGui::TableNextColumn();
    ImGui::BeginChild(_id, ImVec2(0.0f, 62.0f), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextDisabled("%s", _label);
    ImGui::Text("%s", _value);
    ImGui::EndChild();
}
/** @brief クライアント接続状態を表示文字列へ変換します。 */
// 列挙値に対応する日本語ラベルを返し、未定義の値は不明として扱います。
const char *ToString(CLIENT_CONNECTION_STATE _state)
{
    switch (_state)
    {
    case CLIENT_CONNECTION_STATE::DISCONNECTED:
        return "未接続";
    case CLIENT_CONNECTION_STATE::CONNECTING:
        return "接続中";
    case CLIENT_CONNECTION_STATE::CONNECTED:
        return "接続済み";
    default:
        return "不明";
    }
}
/** @brief 切断理由を表示文字列へ変換します。 */
// 列挙値に対応する日本語ラベルを返し、未定義の値は不明として扱います。
const char *ToString(DISCONNECT_REASON _reason)
{
    switch (_reason)
    {
    case DISCONNECT_REASON::NONE:
        return "なし";
    case DISCONNECT_REASON::CLIENT_SHUTDOWN:
        return "クライアント終了";
    case DISCONNECT_REASON::SERVER_SHUTDOWN:
        return "サーバー終了";
    case DISCONNECT_REASON::TIMEOUT:
        return "タイムアウト";
    case DISCONNECT_REASON::PROTOCOL_ERROR:
        return "プロトコルエラー";
    case DISCONNECT_REASON::KICKED:
        return "キック";
    default:
        return "不明";
    }
}
/** @brief 接続状態を色付きで描画します。 */
// 未接続は赤、接続中は黄、接続済みは緑を選び、状態名を描画します。
void DrawClientStatus(CLIENT_CONNECTION_STATE _state)
{
    ImVec4 statusColor{1.0f, 0.45f, 0.35f, 1.0f};
    if (_state == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        statusColor = ImVec4{0.35f, 1.0f, 0.55f, 1.0f};
    }
    else if (_state == CLIENT_CONNECTION_STATE::CONNECTING)
    {
        statusColor = ImVec4{1.0f, 0.75f, 0.25f, 1.0f};
    }
    // 接続状態や切断理由を表示文字列へ変換する関数
    // 列挙値に対応する日本語ラベルを返し、未定義の値は不明として扱います。
    ImGui::TextColored(statusColor, "%s", ToString(_state));
}
/** @brief 通信品質を表示用の段階へ分類します。 */
// RTT・揺らぎ・ロス率を閾値と比較し、3条件をすべて満たす段階として良好・普通・低品質へ分類します。
const char *GetNetworkQualityLabel(float _rttMilliseconds, float _jitterMilliseconds, float _lossPercent)
{
    const NETWORK_QUALITY quality = ClassifyNetworkQuality(_rttMilliseconds, _jitterMilliseconds, _lossPercent);
    if (quality == NETWORK_QUALITY::GOOD)
    {
        return "良好";
    }
    if (quality == NETWORK_QUALITY::FAIR)
    {
        return "普通";
    }
    return "低品質";
}
/** @brief 通信品質ラベルの表示色を取得します。 */
// 良好を緑、普通を黄、それ以外を赤として色を返します。
ImVec4 GetNetworkQualityColor(const char *_qualityLabel)
{
    if (std::strcmp(_qualityLabel, "良好") == 0)
    {
        return ImVec4{0.35f, 1.0f, 0.55f, 1.0f};
    }
    if (std::strcmp(_qualityLabel, "普通") == 0)
    {
        return ImVec4{1.0f, 0.75f, 0.25f, 1.0f};
    }
    return ImVec4{1.0f, 0.45f, 0.35f, 1.0f};
}
/** @brief 履歴グラフの上限を取得します。 */
// 履歴最大値の1.2倍と指定最小上限を比較し、大きい方を返してグラフ上部に余白を確保します。
template <std::size_t Size>
float CalculateGraphScaleMaximum(const std::array<float, Size> &_values, float _minimumScale)
{
    const float maximumValue = *std::max_element(_values.begin(), _values.end());
    return (std::max)(_minimumScale, maximumValue * 1.2f);
}
} // namespace
// 接続中の通信品質を時系列へ記録する関数
// 0.1秒間隔でRTT・到着間隔・揺らぎ・再生遅延を保存し、直近50サンプルの受信・欠損差分からロス率を求めます。
void ClientDebugGui::RecordClientNetworkQuality(const ClientRuntime &_clientRuntime)
{
    const ClientConnection *connection = _clientRuntime.GetConnection();
    if (connection == nullptr || connection->GetState() != CLIENT_CONNECTION_STATE::CONNECTED)
    {
        m_networkHistoryCount = 0;
        m_networkHistoryOffset = 0;
        m_hasPreviousSnapshotCounters = false;
        m_lastNetworkSampleTimeSeconds = -1.0;
        return;
    }

    // 描画フレーム数に依存しない履歴にするため、前回記録から100 ms未満なら採取を見送ります。
    const double totalTimeSeconds = _clientRuntime.GetTimeSystem().GetTotalTime();
    if (m_lastNetworkSampleTimeSeconds >= 0.0 && totalTimeSeconds >= m_lastNetworkSampleTimeSeconds &&
        totalTimeSeconds - m_lastNetworkSampleTimeSeconds < NETWORK_HISTORY_SAMPLE_INTERVAL_SECONDS)
    {
        return;
    }
    // 時計が巻き戻った場合は履歴の書き込み位置と件数を戻し、新しい時系列として記録します。
    if (totalTimeSeconds < m_lastNetworkSampleTimeSeconds)
    {
        m_networkHistoryOffset = 0;
        m_networkHistoryCount = 0;
    }
    m_lastNetworkSampleTimeSeconds = totalTimeSeconds;

    // RTTとSnapshot到着の間隔・揺らぎを、同じ採取時点のサンプルへ揃えます。
    const SnapshotApplier &snapshotApplier = _clientRuntime.GetSnapshotApplier();
    const std::size_t sampleIndex = m_networkHistoryOffset;
    m_rttHistory[sampleIndex] = 0.0f;
    if (connection->HasRtt())
    {
        m_rttHistory[sampleIndex] = static_cast<float>(connection->GetSmoothedRtt().count());
    }
    m_snapshotIntervalHistory[sampleIndex] = static_cast<float>(
        std::chrono::duration<double, std::milli>(connection->GetLatestSnapshotInterval()).count());
    m_jitterHistory[sampleIndex] = static_cast<float>(
        std::chrono::duration<double, std::milli>(connection->GetSnapshotJitter()).count());
    const std::uint64_t snapshotReceivedCount = connection->GetSnapshotReceivedCount();
    const std::uint64_t snapshotLostCount = connection->GetSnapshotLostCount();
    // 累積件数が減った場合は接続の切り替わり等を想定し、前回との差分を0にして負の増分を防ぎます。
    const bool areSnapshotCountersContinuous = m_hasPreviousSnapshotCounters &&
                                               snapshotReceivedCount >= m_previousSnapshotReceivedCount &&
                                               snapshotLostCount >= m_previousSnapshotLostCount;
    if (areSnapshotCountersContinuous)
    {
        m_snapshotReceivedDeltaHistory[sampleIndex] =
            static_cast<float>(snapshotReceivedCount - m_previousSnapshotReceivedCount);
        m_snapshotLostDeltaHistory[sampleIndex] =
            static_cast<float>(snapshotLostCount - m_previousSnapshotLostCount);
    }
    else
    {
        m_snapshotReceivedDeltaHistory[sampleIndex] = 0.0f;
        m_snapshotLostDeltaHistory[sampleIndex] = 0.0f;
    }
    m_previousSnapshotReceivedCount = snapshotReceivedCount;
    m_previousSnapshotLostCount = snapshotLostCount;
    m_hasPreviousSnapshotCounters = true;

    // 直近50サンプルの受信数と欠損数を合計し、古い通信状態に引きずられにくいロス率を求めます。
    constexpr std::size_t RECENT_LOSS_SAMPLE_COUNT = 50;
    const std::size_t recentSampleCount = (std::min)(m_networkHistoryCount + 1, RECENT_LOSS_SAMPLE_COUNT);
    float recentReceivedCount = 0.0f;
    float recentLostCount = 0.0f;
    for (std::size_t sampleOffset = 0; sampleOffset < recentSampleCount; ++sampleOffset)
    {
        const std::size_t recentIndex =
            (sampleIndex + NETWORK_HISTORY_SAMPLE_COUNT - sampleOffset) % NETWORK_HISTORY_SAMPLE_COUNT;
        recentReceivedCount += m_snapshotReceivedDeltaHistory[recentIndex];
        recentLostCount += m_snapshotLostDeltaHistory[recentIndex];
    }
    // 受信と推定欠損の合計を分母に使い、観測対象がまだなければロス率を0とします。
    const float recentSnapshotTotal = recentReceivedCount + recentLostCount;
    m_recentSnapshotLossPercent = 0.0f;
    if (recentSnapshotTotal > 0.0f)
    {
        m_recentSnapshotLossPercent = recentLostCount * 100.0f / recentSnapshotTotal;
    }
    m_snapshotLossHistory[sampleIndex] = m_recentSnapshotLossPercent;
    m_playbackDelayHistory[sampleIndex] = snapshotApplier.GetPlaybackDelayTicks() * SERVER_TICK_MILLISECONDS;

    // 配列末尾で先頭へ戻り、固定件数のリングバッファとして古いサンプルを順次上書きします。
    m_networkHistoryOffset = (m_networkHistoryOffset + 1) % NETWORK_HISTORY_SAMPLE_COUNT;
    m_networkHistoryCount = (std::min)(m_networkHistoryCount + 1, NETWORK_HISTORY_SAMPLE_COUNT);
}

// 通信品質をゲーム情報から分離した独立ウィンドウへ描画する関数
// 接続状態を確認し、RTT・ロス・揺らぎ・再生遅延の現在値と履歴グラフ、累積の受信状況を表示します。
void ClientDebugGui::RenderClientNetworkQualityWindow(ClientRuntime &_clientRuntime)
{
    // 自分の操作切り替えを隠さないよう、初回は右寄せし、小さい画面では折り畳みます。
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({viewport->WorkPos.x + viewport->WorkSize.x - 16, viewport->WorkPos.y + 16},
                            ImGuiCond_FirstUseEver, {1, 0});
    ImGui::SetNextWindowCollapsed(viewport->WorkSize.x < 1460, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(620.0f, 760.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("通信品質##NetworkQuality", nullptr, ImGuiWindowFlags_NoDocking);

    const ClientConnection *connection = _clientRuntime.GetConnection();
    if (connection == nullptr || connection->GetState() != CLIENT_CONNECTION_STATE::CONNECTED)
    {
        ImGui::TextDisabled("サーバーへの接続を待っています...");
        ImGui::End();
        return;
    }

    float rttMilliseconds = 0.0f;
    if (connection->HasRtt())
    {
        rttMilliseconds = static_cast<float>(connection->GetSmoothedRtt().count());
    }
    const float snapshotIntervalMilliseconds = static_cast<float>(
        std::chrono::duration<double, std::milli>(connection->GetLatestSnapshotInterval()).count());
    const float jitterMilliseconds = static_cast<float>(
        std::chrono::duration<double, std::milli>(connection->GetSnapshotJitter()).count());
    // 累積ロスと直近のロスを分け、品質の段階判定には最近の通信状態を使います。
    const float cumulativeSnapshotLossPercent = static_cast<float>(connection->GetSnapshotLossRatePercent());
    const float recentSnapshotLossPercent = m_recentSnapshotLossPercent;
    const float playbackDelayMilliseconds =
        _clientRuntime.GetSnapshotApplier().GetPlaybackDelayTicks() * SERVER_TICK_MILLISECONDS;
    const char *qualityLabel =
        GetNetworkQualityLabel(rttMilliseconds, jitterMilliseconds, recentSnapshotLossPercent);

    ImGui::TextUnformatted("観測した通信品質");
    ImGui::SameLine();
    // 通信品質に対応する表示色を取得する関数
    // 良好を緑、普通を黄、それ以外を赤として色を返します。
    ImGui::TextColored(GetNetworkQualityColor(qualityLabel), "%s", qualityLabel);
    ImGui::TextDisabled("30秒分の履歴を100 ms間隔で記録しています。ロス率は直近5秒の移動窓です。");

    if (ImGui::BeginTable("NetworkQualitySummary", 4, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextRow();
        DrawMetricCard("SmoothedRtt", "平滑化RTT", std::format("{:.0f} ms", rttMilliseconds).c_str());
        DrawMetricCard("RecentLoss5s", "直近ロス（5秒）",
                       std::format("{:.2f}%", recentSnapshotLossPercent).c_str());
        DrawMetricCard("Jitter", "ジッター", std::format("{:.1f} ms", jitterMilliseconds).c_str());
        DrawMetricCard("PlaybackDelay", "再生遅延",
                       std::format("{:.1f} ms", playbackDelayMilliseconds).c_str());
        ImGui::EndTable();
    }

    // 自動調整のON/OFFで再生遅延と表示の滑らかさを比べられるよう、目標と現在の遅延を並べて表示します。
    const SnapshotApplier &snapshotApplier = _clientRuntime.GetSnapshotApplier();
    bool isAdaptiveDelayEnabled = snapshotApplier.IsAdaptiveDelayEnabled();
    if (ImGui::Checkbox("補間遅延の自動調整##AdaptiveInterpolation", &isAdaptiveDelayEnabled))
    {
        _clientRuntime.SetAdaptiveInterpolationEnabled(isAdaptiveDelayEnabled);
    }
    ImGui::SameLine();
    if (snapshotApplier.IsAdaptiveDelayEnabled())
    {
        ImGui::TextDisabled("使用中 %.1f ms / 目標 %.1f ms",
                            snapshotApplier.GetEffectiveDelaySeconds() * 1000.0f,
                            snapshotApplier.GetAdaptiveTargetDelaySeconds() * 1000.0f);
    }
    else
    {
        ImGui::TextDisabled("サーバー設定の固定値 %.1f ms", snapshotApplier.GetEffectiveDelaySeconds() * 1000.0f);
    }

    // 履歴が満杯なら次の書き込み位置が最古なので、そこを起点に時系列順のグラフへ並べます。
    const int historyCount = static_cast<int>(m_networkHistoryCount);
    int historyOffset = 0;
    if (m_networkHistoryCount == NETWORK_HISTORY_SAMPLE_COUNT)
    {
        historyOffset = static_cast<int>(m_networkHistoryOffset);
    }
    const ImVec2 graphSize{-1.0f, 72.0f};
    ImGui::TextUnformatted("遅延 - 平滑化したPing/Pongの往復時間");
    ImGui::PlotLines("##RttHistory", m_rttHistory.data(), historyCount, historyOffset,
                     std::format("現在 {:.0f} ms", rttMilliseconds).c_str(), 0.0f,
                     CalculateGraphScaleMaximum(m_rttHistory, 200.0f), graphSize);

    ImGui::TextUnformatted("スナップショット到着間隔 - 急増は停止や集中を示します");
    ImGui::PlotLines("##SnapshotIntervalHistory", m_snapshotIntervalHistory.data(), historyCount,
                     historyOffset, std::format("現在 {:.1f} ms", snapshotIntervalMilliseconds).c_str(), 0.0f,
                     CalculateGraphScaleMaximum(m_snapshotIntervalHistory, 100.0f), graphSize);

    ImGui::TextUnformatted("スナップショットジッター - 平滑化後の時間変動");
    ImGui::PlotLines("##JitterHistory", m_jitterHistory.data(), historyCount, historyOffset,
                     std::format("現在 {:.1f} ms", jitterMilliseconds).c_str(), 0.0f,
                     CalculateGraphScaleMaximum(m_jitterHistory, 50.0f), graphSize);

    ImGui::TextUnformatted("スナップショットロス - 観測したサーバースナップショットの欠落");
    ImGui::PlotLines("##SnapshotLossHistory", m_snapshotLossHistory.data(), historyCount, historyOffset,
                     std::format("直近5秒 {:.2f}%", recentSnapshotLossPercent).c_str(), 0.0f,
                     CalculateGraphScaleMaximum(m_snapshotLossHistory, 5.0f), graphSize);

    ImGui::TextUnformatted("再生遅延 - 最新スナップショットより後ろの描画時系列");
    ImGui::PlotLines("##PlaybackDelayHistory", m_playbackDelayHistory.data(), historyCount, historyOffset,
                     std::format("現在 {:.1f} ms", playbackDelayMilliseconds).c_str(), 0.0f,
                     CalculateGraphScaleMaximum(m_playbackDelayHistory, 200.0f), graphSize);

    ImGui::Separator();
    ImGui::Text("スナップショット: %llu 受信 / %llu 推定欠落 / 累積 %.2f%%",
                static_cast<unsigned long long>(connection->GetSnapshotReceivedCount()),
                static_cast<unsigned long long>(connection->GetSnapshotLostCount()),
                cumulativeSnapshotLossPercent);
    ImGui::Text("到着間隔最大: %.1f ms  最終サーバーパケット: %.3f sec 前",
                std::chrono::duration<double, std::milli>(connection->GetMaximumSnapshotInterval()).count(),
                std::chrono::duration<double>(connection->GetTimeSinceLastServerPacket()).count());
    ImGui::TextDisabled("判定基準は表示上の目安です: 良好はRTT <80 ms、ジッター <10 ms、ロス <1%%。");
    ImGui::End();
}

/** @brief FPSと通信品質を入力を受け取らない画面上端の一行に描きます。 */
void ClientDebugGui::RenderCompactTelemetry(const ClientRuntime& _clientRuntime)
{
    auto* viewport = ImGui::GetMainViewport();
    const ImVec2 pos = viewport->WorkPos;
    const ImVec2 end(pos.x + viewport->WorkSize.x, pos.y + TELEMETRY_HEIGHT);
    auto& draw = *ImGui::GetForegroundDrawList(viewport);
    draw.PushClipRect(pos, end, true);
    draw.AddRectFilled(pos, end, IM_COL32(13, 21, 26, 220));

    const float fps = ImGui::GetIO().Framerate;
    const auto* connection = _clientRuntime.GetConnection();
    const bool connected = connection && connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED;
    const bool hasIntervals = connected && connection->GetSnapshotReceivedCount() >= 2;
    const auto rtt = connected && connection->HasRtt()
        ? std::format("{}", connection->GetSmoothedRtt().count()) : "--";
    auto line = std::format("FPS {}   RTT {} ms",
        fps > 0 ? std::format("{:.0f}", fps) : "--", rtt);
    const auto frame = fps > 0 ? std::format("{:.1f}", 1000.0f / fps) : "--";
    const auto jitter = hasIntervals ? std::format("{:.1f}",
        std::chrono::duration<double, std::milli>(connection->GetSnapshotJitter()).count()) : "--";
    const auto loss = hasIntervals ? std::format("{:.2f}", connection->GetSnapshotLossRatePercent()) : "--";
    constexpr float FONT_SIZE = 14.0f;
    auto* font = ImGui::GetFont();
    // 幅が足りないときはFPSとRTTを優先し、項目の途中で切れるのを避けます。
    for (const auto& metric : {std::format("Frame {} ms", frame), std::format("Jitter {} ms", jitter),
                               std::format("Loss {}%", loss)})
    {
        auto next = line + "   " + metric;
        if (font->CalcTextSizeA(FONT_SIZE, FLT_MAX, 0, next.c_str()).x > viewport->WorkSize.x - 16.0f) break;
        line = std::move(next);
    }
    draw.AddText(font, FONT_SIZE, {pos.x + 8.0f, pos.y + (TELEMETRY_HEIGHT - FONT_SIZE) * 0.5f},
        IM_COL32(235, 241, 243, 255), line.c_str());
    draw.PopClipRect();
}

void ClientDebugGui::ToggleNetworkGraphs()
{
    isNetworkGraphsVisible = !isNetworkGraphsVisible;
}

void ClientDebugGui::RenderNetworkGraphs() const
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    constexpr float MARGIN = 8.0f;
    const float width = (std::min)(260.0f, viewport->WorkSize.x - 2.0f * MARGIN);
    if (width < 80.0f)
    {
        return;
    }

    // F1の数値表示を避け、照準の外側に置く。クリックとキー入力はゲームに渡す。
    const ImVec2 position{viewport->WorkPos.x + viewport->WorkSize.x - MARGIN,
        viewport->WorkPos.y + TELEMETRY_HEIGHT + MARGIN};
    ImGui::SetNextWindowPos(position, ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.80f);
    constexpr auto WINDOW_FLAGS = ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration
        | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize;
    ImGui::Begin("##NetworkGraphsOverlay", nullptr, WINDOW_FLAGS);
    if (m_networkHistoryCount < 2)
    {
        ImGui::TextUnformatted("F2  通信サンプル待機中");
        ImGui::End();
        return;
    }

    const int count = static_cast<int>(m_networkHistoryCount);
    int oldest = 0;
    if (m_networkHistoryCount == NETWORK_HISTORY_SAMPLE_COUNT)
    {
        oldest = static_cast<int>(m_networkHistoryOffset);
    }
    const std::size_t latest = (m_networkHistoryOffset + NETWORK_HISTORY_SAMPLE_COUNT - 1) % NETWORK_HISTORY_SAMPLE_COUNT;
    const auto plot = [&](const char* _label, const auto& _samples, const char* _unit, float _minimumScale)
    {
        const float peak = *std::max_element(_samples.begin(), _samples.begin() + count);
        const float scale = (std::max)(_minimumScale, peak * 1.2f);
        const std::string caption = std::format("{}  {:.1f} {}", _label, _samples[latest], _unit);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::PushID(_label);
        ImGui::PlotLines("##history", _samples.data(), count, oldest, caption.c_str(),
            0.0f, scale, ImVec2(0.0f, 30.0f));
        ImGui::PopID();
    };
    plot("RTT", m_rttHistory, "ms", 200.0f);
    plot("Jitter", m_jitterHistory, "ms", 50.0f);
    plot("Snapshot loss (5s)", m_snapshotLossHistory, "%", 5.0f);
    ImGui::End();
}

// クライアント情報とネットワークショーケースUIを描画する関数
// 接続とプレイヤー状態を表示し、自動移動や遅延・ロス注入を操作できるようにして通信品質の記録と描画を行います。
void ClientDebugGui::Render(ClientRuntime &_clientRuntime)
{
    // 設定画面を開き直したときも、移動していた時間に採取した履歴を表示する。
    RecordClientNetworkQuality(_clientRuntime);
    const bool botEnabled = _clientRuntime.IsBotControlled();
    if (!_clientRuntime.IsBuiltInDebugGuiVisible())
    {
        if (isNetworkGraphsVisible)
        {
            RenderNetworkGraphs();
        }
        if (botEnabled && _clientRuntime.GetScene() == CLIENT_FRONTEND_SCENE::GAME &&
            _clientRuntime.GetGamePhase() == CLIENT_GAME_PHASE::PLAYING)
        {
            const auto* viewport = ImGui::GetMainViewport();
            auto* draw = ImGui::GetForegroundDrawList();
            const char* label = "BOT操作  |  F3で切替";
            const ImVec2 size = ImGui::CalcTextSize(label);
            const float x = viewport->WorkPos.x + (viewport->WorkSize.x - size.x) * .5f;
            const float y = viewport->WorkPos.y + viewport->WorkSize.y - size.y - 24.0f;
            draw->AddRectFilled({x-10,y-5}, {x+size.x+10,y+size.y+5}, IM_COL32(15,22,26,220), 4);
            draw->AddText({x,y}, IM_COL32(255,205,97,255), label);
        }
        _clientRuntime.RenderDebugGuiExtension();
        return;
    }

    const WindowSystem &windowSystem = _clientRuntime.GetWindowSystem();
    const TimeSystem &timeSystem = _clientRuntime.GetTimeSystem();
    const GameWorld &world = _clientRuntime.GetWorld();
    const ClientConnection *connection = _clientRuntime.GetConnection();
    CLIENT_CONNECTION_STATE connectionState = CLIENT_CONNECTION_STATE::DISCONNECTED;
    if (connection != nullptr)
    {
        connectionState = connection->GetState();
    }
    ImGui::SetNextWindowSize(ImVec2(760.0f, 680.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("クライアント情報##ClientInformation");
    ImGui::TextUnformatted("HKFrameWorkV2 クライアント");
    ImGui::SameLine();
    // クライアントの接続状態を色付きで表示する関数
    // 未接続は赤、接続中は黄、接続済みは緑を選び、状態名を描画します。
    if (!connection && _clientRuntime.GetScene() == CLIENT_FRONTEND_SCENE::LOBBY)
        ImGui::TextDisabled("対戦サーバー接続前");
    else
        DrawClientStatus(connectionState);

    ImGui::SeparatorText("自分のキャラクター");
    bool control = botEnabled;
    ImGui::BeginDisabled(_clientRuntime.IsMatchEnded());
    if (ImGui::Checkbox("BOT操作##PlayerBot", &control))
        _clientRuntime.SetBotControlled(control);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", control ? "F3を閉じると試合中は自動操作" : "手動操作");
    ImGui::TextWrapped("自分のキャラクターが自動で移動・射撃します。試合終了や切断で手動に戻ります。");
    ImGui::SeparatorText("関心範囲");
    bool isInterestRangeVisible = _clientRuntime.IsInterestRangeVisible();
    if (ImGui::Checkbox("関心範囲を表示##InterestRange", &isInterestRangeVisible))
    {
        _clientRuntime.SetInterestRangeVisible(isInterestRangeVisible);
    }
    const float interestRadius = _clientRuntime.GetInterestRadius();
    if (interestRadius > 0.0f)
    {
        ImGui::Text("サーバーの関心半径: %.1f m", interestRadius);
        ImGui::Text("同期中のオブジェクト: %zu", _clientRuntime.GetSnapshotApplier().GetTrackedObjectCount());
        if (isInterestRangeVisible)
        {
            DrawInterestRangePreview(_clientRuntime);
        }
    }
    else
    {
        ImGui::TextDisabled("関心範囲: 未受信");
    }
    ImGui::TextDisabled("F1: FPS・通信情報の数値表示");
#ifdef _DEBUG
    ImGui::Separator();
    if (ImGui::Button("シェーダ再読み込み (F6)"))
    {
        DebugGuiSystem::ReloadShaders();
    }
    if (!DebugGuiSystem::GetShaderReloadStatus().empty())
    {
        ImGui::TextWrapped("%s", DebugGuiSystem::GetShaderReloadStatus().c_str());
    }
#endif

    SceneLighting &sceneLighting = _clientRuntime.GetRenderSystem().GetSceneLighting();
    ImGui::SeparatorText("ライティング");
    ImGui::DragFloat3("光の向き##SceneLighting", &sceneLighting.m_direction.x, 0.01f);
    ImGui::ColorEdit3("光の色##SceneLighting", &sceneLighting.m_color.x);
    ImGui::DragFloat("光の強度##SceneLighting", &sceneLighting.m_intensity, 0.01f, 0.0f, 8.0f);
    ImGui::ColorEdit3("環境光の色##SceneLighting", &sceneLighting.m_ambientColor.x);
    ImGui::DragFloat("環境光の強度##SceneLighting", &sceneLighting.m_ambientIntensity, 0.01f, 0.0f, 1.0f);
    ImGui::DragFloat("スペキュラべき乗##SceneLighting", &sceneLighting.m_specularPower, 1.0f, 1.0f, 256.0f);
    ImGui::DragFloat("スペキュラ強度##SceneLighting", &sceneLighting.m_specularIntensity, 0.01f, 0.0f, 4.0f);
    PostProcess &postProcess = _clientRuntime.GetRenderSystem().GetPostProcess();
    int postProcessIndex = static_cast<int>(postProcess.GetEffect());
    const char *postProcessItems = "コピー\0グレースケール\0ビネット\0";
    if (ImGui::Combo("ポストプロセス##PostProcess", &postProcessIndex, postProcessItems))
    {
        postProcess.SetEffect(static_cast<POST_PROCESS_EFFECT>(postProcessIndex));
    }

    ImGui::SeparatorText("操作");
    float mouseSensitivity = _clientRuntime.GetMouseSensitivity();
    if (ImGui::SliderFloat("マウス感度##Controls", &mouseSensitivity, ClientOptions::MIN_MOUSE_SENSITIVITY,
                           ClientOptions::MAX_MOUSE_SENSITIVITY, "%.2f x"))
    {
        _clientRuntime.SetMouseSensitivity(mouseSensitivity);
    }
    // ドラッグ中は毎フレーム保存せず、操作を離した時点で設定画面と同じファイルへ保存します。
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        _clientRuntime.SaveClientOptions();
    }
    ClientAutoInput &autoInput = _clientRuntime.GetAutoInput();
    ImGui::BeginDisabled(control);
    bool isAutoStrafeEnabled = autoInput.IsStrafeEnabled();
    if (ImGui::Checkbox("自動左右移動##AutoInput", &isAutoStrafeEnabled))
    {
        autoInput.SetStrafeEnabled(isAutoStrafeEnabled);
    }
    float strafeHalfPeriod = autoInput.GetStrafeHalfPeriodSeconds();
    if (ImGui::SliderFloat("片道の時間##AutoInput", &strafeHalfPeriod,
                           ClientAutoInput::MIN_STRAFE_HALF_PERIOD_SECONDS,
                           ClientAutoInput::MAX_STRAFE_HALF_PERIOD_SECONDS, "%.1f 秒"))
    {
        autoInput.SetStrafeHalfPeriodSeconds(strafeHalfPeriod);
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("試合中のみ動作します。A/D・左右キーを押している間は手動入力を優先します。");
#ifdef _DEBUG
    ShadowSettings &shadowSettings = _clientRuntime.GetRenderSystem().GetShadowSettings();
    ImGui::SeparatorText("シャドウ設定");
    ImGui::Checkbox("影を適用##ShadowSettings", &sceneLighting.m_isShadowEnabled);
    const char *shadowResolutionItems = "1024\0"
                                        "2048\0"
                                        "4096\0";
    int shadowResolutionIndex = 1;
    if (shadowSettings.m_resolution == 1024)
    {
        shadowResolutionIndex = 0;
    }
    else if (shadowSettings.m_resolution == 4096)
    {
        shadowResolutionIndex = 2;
    }
    if (ImGui::Combo("解像度##ShadowSettings", &shadowResolutionIndex, shadowResolutionItems))
    {
        if (shadowResolutionIndex == 0)
        {
            shadowSettings.m_resolution = 1024;
        }
        else if (shadowResolutionIndex == 2)
        {
            shadowSettings.m_resolution = 4096;
        }
        else
        {
            shadowSettings.m_resolution = 2048;
        }
    }
    ImGui::DragFloat("描画範囲##ShadowSettings", &shadowSettings.m_extent, 1.0f, 1.0f, 300.0f);
    ImGui::DragFloat("定数バイアス##ShadowSettings", &shadowSettings.m_constantBias, 0.0001f, 0.0f, 0.05f,
                     "%.5f");
    ImGui::DragFloat("法線オフセット##ShadowSettings", &shadowSettings.m_normalOffset, 0.001f, 0.0f, 1.0f,
                     "%.3f");
    ImGui::DragInt("DepthBias##ShadowSettings", &shadowSettings.m_depthBias, 10.0f, 0, 100000);
    ImGui::DragFloat("SlopeScaledDepthBias##ShadowSettings", &shadowSettings.m_slopeScaledDepthBias, 0.05f,
                     0.0f, 10.0f);
    ImGui::Checkbox("ライト錐台を表示##ShadowSettings", &shadowSettings.m_isFrustumVisible);
    ImGui::SeparatorText("シャドウマッププレビュー");
    if (ID3D11ShaderResourceView *shadowResource = _clientRuntime.GetRenderSystem().GetShadowMapResource())
    {
        ImGui::Text("解像度: %u", _clientRuntime.GetRenderSystem().GetShadowMapResolution());
        ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(shadowResource)),
                     ImVec2(180.0f, 180.0f));
    }
#endif

    float framesPerSecond = 0.0f;
    if (timeSystem.GetDeltaTime() > 0.0f)
    {
        framesPerSecond = 1.0f / timeSystem.GetDeltaTime();
    }
    std::string clientIdText = "なし";
    if (connection != nullptr && connectionState == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        clientIdText = std::format("{}", connection->GetClientId());
    }
    std::string rttText = "なし";
    if (connection != nullptr && connection->HasRtt())
    {
        rttText = std::format("{} ms", connection->GetSmoothedRtt().count());
    }
    std::string snapshotLossText = "なし";
    if (connection != nullptr)
    {
        snapshotLossText = std::format("{:.2f}%", m_recentSnapshotLossPercent);
    }
    if (ImGui::BeginTable("ClientSummary", 4, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextRow();
        DrawMetricCard("Fps", "FPS", std::format("{:.1f}", framesPerSecond).c_str());
        DrawMetricCard("ClientId", "クライアントID", clientIdText.c_str());
        DrawMetricCard("SmoothedRtt", "平滑化RTT", rttText.c_str());
        DrawMetricCard("RecentLoss5s", "直近ロス（5秒）", snapshotLossText.c_str());
        ImGui::EndTable();
    }

    if (ImGui::BeginTabBar("ClientTabs"))
    {
        if (ImGui::BeginTabItem("概要"))
        {
            if (!_clientRuntime.GetScenarioName().empty())
            {
                ImGui::Text("シナリオ: %s", _clientRuntime.GetScenarioName().c_str());
                ImGui::TextWrapped("期待結果: %s", _clientRuntime.GetScenarioExpectedResult().c_str());
                ImGui::Separator();
            }

            if (ImGui::BeginTable("ClientOverviewTable", 2,
                                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("項目");
                ImGui::TableSetupColumn("値");
                ImGui::TableHeadersRow();
                const auto row = [](const char *_label, const std::string &_value) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(_label);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(_value.c_str());
                };
                row("接続状態", ToString(connectionState));
                if (connectionState == CLIENT_CONNECTION_STATE::DISCONNECTED)
                {
                    row("実接続IP方式", "未接続");
                }
                else
                {
                    row("実接続IP方式", GetConfirmedAddressFamily(_clientRuntime.GetConfirmedEndpointLabel()));
                }
                if (_clientRuntime.GetConfirmedEndpointLabel().empty())
                {
                    row("採用経路", "未採用");
                }
                else
                {
                    row("採用経路", _clientRuntime.GetConfirmedEndpointLabel());
                }
                row("クライアントID", clientIdText);
                row("直前の不一致指紋", _clientRuntime.GetLastConnectionDiagnostic());
                if (connection != nullptr)
                {
                    row("最終切断理由", ToString(connection->GetLastDisconnectReason()));
                }
                else
                {
                    row("最終切断理由", "なし");
                }
                row("ウィンドウ",
                    std::format("{} x {}", windowSystem.GetClientWidth(), windowSystem.GetClientHeight()));
                row("フレーム時間", std::format("{:.3f} ms", timeSystem.GetDeltaTime() * 1000.0f));
                row("固定フレーム時間", std::format("{:.3f} ms", timeSystem.GetFixedDeltaTime() * 1000.0f));
                row("経過時間", std::format("{:.1f} sec", timeSystem.GetTotalTime()));
                ImGui::EndTable();
            }

            ImGui::TextDisabled("詳細な時系列テレメトリは別の通信品質ウィンドウに表示されます。");
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("通信テスト"))
        {
            ImGui::TextUnformatted("通信条件プリセット");
            ImGui::TextDisabled("RTTはアップロードとダウンロードへ均等に分割されます。ロス注入はアップロード"
                                "だけに作用します。");
            // Reliable層の下にあるLossyTransportを探し、人工的な通信障害を操作できる場合だけ設定を出します。
            INetworkTransport* debugTransport = nullptr;
            // タイトルや退出後はTransportを持たないため、参照を取得しません。
            if (_clientRuntime.HasTransport())
            {
                debugTransport = &_clientRuntime.GetTransport();
            }
            if (auto *reliableTransport = dynamic_cast<ReliableTransport *>(debugTransport))
            {
                debugTransport = &reliableTransport->GetInner();
            }
            if (auto *lossyTransport = dynamic_cast<LossyTransport *>(debugTransport))
            {
                for (std::size_t presetIndex = 0; presetIndex < NETWORK_SHOWCASE_PRESETS.size();
                     ++presetIndex)
                {
                    const NetworkShowcasePreset &preset = NETWORK_SHOWCASE_PRESETS[presetIndex];
                    if (presetIndex > 0)
                    {
                        ImGui::SameLine();
                    }
                    const std::string presetLabel = std::format("{}##{}", preset.m_label, preset.m_id);
                    if (ImGui::Button(presetLabel.c_str()))
                    {
                        // プリセットの往復遅延を送受信へ分割し、送信方向の破棄率と合わせて適用します。
                        lossyTransport->SetRoundTripDelay(
                            std::chrono::milliseconds{preset.m_roundTripDelayMilliseconds});
                        lossyTransport->SetDropRate(preset.m_uploadDropRate);
                    }
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("%s", preset.m_description);
                    }
                }

                ImGui::SeparatorText("手動注入");
                int roundTripDelayMilliseconds =
                    static_cast<int>(lossyTransport->GetRoundTripDelay().count());
                if (ImGui::SliderInt("注入RTT (ms)##InjectedRtt", &roundTripDelayMilliseconds, 0, 1000))
                {
                    lossyTransport->SetRoundTripDelay(std::chrono::milliseconds{roundTripDelayMilliseconds});
                }
                // 画面のパーセント値とTransportが使う0～1の確率を相互に変換します。
                float uploadDropRatePercent = lossyTransport->GetDropRate() * 100.0f;
                if (ImGui::SliderFloat("注入アップロードロス (%)##InjectedUploadLoss", &uploadDropRatePercent,
                                       0.0f, 30.0f, "%.1f%%"))
                {
                    lossyTransport->SetDropRate(uploadDropRatePercent / 100.0f);
                }
                ImGui::Text("適用遅延: アップロード %lld ms / ダウンロード %lld ms",
                            lossyTransport->GetSendDelay().count(),
                            lossyTransport->GetReceiveDelay().count());

                // 固定設定を保ったまま、一時的な遅延や次の送信の重複で再送・重複排除の挙動を確認します。
                if (ImGui::Button("300 ms遅延を1 sec注入##InjectBurst"))
                {
                    lossyTransport->TriggerRoundTripDelayBurst(std::chrono::milliseconds{300},
                                                               std::chrono::milliseconds{1000});
                }
                ImGui::SameLine();
                if (ImGui::Button("次のアップロードを複製##DuplicateUpload"))
                {
                    lossyTransport->TriggerDuplicateNextSend();
                }

                ImGui::SeparatorText("注入カウンター");
                if (ImGui::BeginTable("InjectionCounters", 4,
                                      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
                {
                    ImGui::TableSetupColumn("送信試行");
                    ImGui::TableSetupColumn("注入ドロップ");
                    ImGui::TableSetupColumn("アップロード待ち");
                    ImGui::TableSetupColumn("ダウンロード待ち");
                    ImGui::TableHeadersRow();
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%zu", lossyTransport->GetSendAttemptCount());
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%zu", lossyTransport->GetDroppedCount());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%zu", lossyTransport->GetDelayedPacketCount());
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%zu", lossyTransport->GetDelayedReceivePacketCount());
                    ImGui::EndTable();
                }
                ImGui::TextDisabled("注入ドロップはテスト用の操作です。通信品質のスナップショットロスは受信品"
                                    "質の観測値です。");
            }
            else if (debugTransport == nullptr)
            {
                ImGui::TextDisabled("未接続です。参加後に通信条件を設定できます。");
            }
            else
            {
                ImGui::TextDisabled("このクライアント通信は通信条件の注入に対応していません。");
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("ワールド"))
        {
            if (ImGui::BeginTable("WorldSummary", 5, ImGuiTableFlags_SizingStretchSame))
            {
                ImGui::TableNextRow();
                DrawMetricCard("Objects", "オブジェクト", std::format("{}", world.GetObjectCount()).c_str());
                DrawMetricCard("Update", "更新", std::format("{}", world.GetUpdateObjectCount()).c_str());
                DrawMetricCard("Fixed", "固定更新",
                               std::format("{}", world.GetFixedUpdateObjectCount()).c_str());
                DrawMetricCard("CreateQueue", "生成待ち",
                               std::format("{}", world.GetCreateRequestCount()).c_str());
                DrawMetricCard("DestroyQueue", "破棄待ち",
                               std::format("{}", world.GetDestroyRequestCount()).c_str());
                ImGui::EndTable();
            }

            if (ImGui::BeginTable("ObjectTable", 6,
                                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
                                  ImVec2(0.0f, 390.0f)))
            {
                ImGui::TableSetupColumn("ID");
                ImGui::TableSetupColumn("名前");
                ImGui::TableSetupColumn("更新");
                ImGui::TableSetupColumn("固定更新");
                ImGui::TableSetupColumn("破棄");
                ImGui::TableSetupColumn("位置");
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableHeadersRow();
                world.ForEachObject([](const GameObject &_object) {
                    const Transform &transform = _object.GetTransform();
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%u", _object.GetId());
                    ImGui::TableSetColumnIndex(1);
                    if (_object.GetName().empty())
                    {
                        ImGui::TextUnformatted("(名前なし)");
                    }
                    else
                    {
                        ImGui::TextUnformatted(_object.GetName().c_str());
                    }
                    ImGui::TableSetColumnIndex(2);
                    if (_object.IsUpdateEnabled())
                    {
                        ImGui::TextUnformatted("有効");
                    }
                    else
                    {
                        ImGui::TextUnformatted("無効");
                    }
                    ImGui::TableSetColumnIndex(3);
                    if (_object.IsFixedUpdateEnabled())
                    {
                        ImGui::TextUnformatted("有効");
                    }
                    else
                    {
                        ImGui::TextUnformatted("無効");
                    }
                    ImGui::TableSetColumnIndex(4);
                    if (_object.IsDestroyRequested())
                    {
                        ImGui::TextUnformatted("要求済み");
                    }
                    else
                    {
                        ImGui::TextUnformatted("未要求");
                    }
                    ImGui::TableSetColumnIndex(5);
                    ImGui::Text("(%.2f, %.2f, %.2f)", transform.m_position.x, transform.m_position.y,
                                transform.m_position.z);
                });
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();

    // 対戦先の通信情報がないロビーでは操作パネルだけを表示します。
    if (connection) RenderClientNetworkQualityWindow(_clientRuntime);
    _clientRuntime.RenderDebugGuiExtension();
}
