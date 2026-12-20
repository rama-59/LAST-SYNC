#include "HudSystem.h"
#include "MatchScoreHud.h"
#include "HKGameShared/World/PlayerStateComponent.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <format>
#include <vector>

#include "HKGameShared/World/AmmoTuning.h"
#include "HKGameShared/World/MatchTuning.h"
#include "HKGameShared/World/LagCompensation.h"
#include "HKGameShared/Physics/PlayerBody.h"
#include "HKGameShared/World/PlayerPresentation.h"

#include "06-World/GameObject.h"
#include "11-Component/02-Renderer/RendererComponent.h"

#include "HKGameShared/World/PlayerStateSnapshot.h"

#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"

#include "HKClientRuntime/Presentation/UI/Hud/HudState.h"

#include "HKClientRuntime/Presentation/UI/Layout/UiLayoutSerializer.h"

#include "99-ThirdParty/Include/imgui/imgui.h"

namespace
{
    /** @brief 照準を避けて画面上部に入力の確認遅延と予測停止を区別して表示します。 */
    void DrawInputWarning(INPUT_CONFIRMATION_STATE _state, const ImGuiViewport& _viewport, float _topInset)
    {
        if (_state == INPUT_CONFIRMATION_STATE::NORMAL) return;

        const bool stopped = _state == INPUT_CONFIRMATION_STATE::STALLED;
        const char* text = stopped ? "CONNECTION UNSTABLE  -  WAITING FOR SERVER" : "NETWORK DELAY";
        const ImU32 color = stopped ? IM_COL32(255, 132, 110, 255) : IM_COL32(255, 213, 104, 255);
        const ImVec2 size = ImGui::CalcTextSize(text);
        const float x = _viewport.WorkPos.x + (_viewport.WorkSize.x - size.x) * 0.5f;
        const float y = _viewport.WorkPos.y + _topInset + _viewport.WorkSize.y * 0.18f;
        auto* draw = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
        draw->AddRectFilled({ x - 12, y - 6 }, { x + size.x + 12, y + size.y + 6 }, IM_COL32(15, 18, 24, 225), 5.0f);
        draw->AddText({ x, y }, color, text);
    }

    /** @brief 左上の小地図の下に、往復時間と直近のロス率を品質の色で表示します。 */
    void DrawNetworkStatus(const ClientConnection& _connection, float _lossPercent,
        const ImGuiViewport& _viewport, float _topInset)
    {
        std::optional<float> rtt;
        if (_connection.HasRtt())
        {
            rtt = static_cast<float>(_connection.GetSmoothedRtt().count());
        }
        const float jitter = static_cast<float>(
            std::chrono::duration<double, std::milli>(_connection.GetSnapshotJitter()).count());
        const NETWORK_QUALITY quality = ClassifyNetworkQuality(rtt.value_or(0.0f), jitter, _lossPercent);
        const ImU32 color = quality == NETWORK_QUALITY::GOOD ? IM_COL32(150, 220, 140, 255)
            : quality == NETWORK_QUALITY::FAIR ? IM_COL32(255, 213, 104, 255)
            : IM_COL32(255, 132, 110, 255);
        const std::string text = FormatNetworkStatus(rtt, _lossPercent);
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        // 小地図（余白16、辺188）の直下に置き、右上の残り人数やキルログと重ねません。
        const ImVec2 position{ _viewport.WorkPos.x + 16.0f, _viewport.WorkPos.y + _topInset + 212.0f };
        auto* draw = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
        draw->AddRectFilled(position, { position.x + size.x + 16.0f, position.y + size.y + 8.0f },
            IM_COL32(15, 18, 24, 205), 3.0f);
        draw->AddText({ position.x + 8.0f, position.y + 4.0f }, color, text.c_str());
    }

    // サーバーのリロード時間Tickから求め、HUDのゲージとゲームルールをそろえます。
    constexpr float RELOAD_DURATION_MILLISECONDS =
        static_cast<float>(AmmoTuning::RELOAD_DURATION_TICKS) * 1000.0f / LagCompensation::SERVER_TICK_RATE;

    /** @brief 指定HUD状態だけを表示するビットマスクを生成します。 */
    std::uint32_t StateMask(HUD_STATE _state)
    {
        return 1U << static_cast<unsigned int>(_state);
    }

    /** @brief 味方の名前は壁越しにも青で表示し、ほかの名前は視線が通る時に表示します。
     * @param[in] _runtime 補間済み描画座標と表示名を保持する実行状態です。
     * @param[in] _viewport 描画先の画面領域です。 */
    void DrawPlayerNametags(const ClientRuntime& _runtime, const ImGuiViewport& _viewport)
    {
        const ClientConnection* connection = _runtime.GetConnection();
        if (connection == nullptr)
        {
            return;
        }
        const ClientId localId = connection->GetClientId();
        // CameraBaseの参照用APIが非constのため、描画フレームのカメラ値をコピーして読み取ります。
        SceneCamera camera = _runtime.GetRenderSystem().GetCamera();
        const auto view = camera.GetView(false);
        const auto projection = camera.GetProj(false);
        DirectX::XMFLOAT4X4 viewProjection;
        DirectX::XMStoreFloat4x4(&viewProjection,
            DirectX::XMLoadFloat4x4(&view) * DirectX::XMLoadFloat4x4(&projection));
        const auto cameraPosition = camera.GetPos();
        ImDrawList* draw = ImGui::GetBackgroundDrawList();
        _runtime.GetWorld().ForEachObject([&](const GameObject& _object)
        {
            const PlayerState* state = GetPlayerState(_object);
            const auto* renderer = _object.GetComponent<RendererComponent>();
            if (state == nullptr || state->m_clientIdValue == localId
                || state->m_lifeState != PLAYER_LIFE_STATE::ALIVE
                || renderer == nullptr || !renderer->IsEnabled())
            {
                return;
            }
            const bool ally = _runtime.GetMatchStatus().GetRelation(state->m_clientIdValue) == MatchStatus::Relation::Ally;
            const auto assignedName = _runtime.GetPlayerDisplayName(state->m_clientIdValue);
            const std::string fallback = assignedName.empty() ? std::format("P{}", state->m_clientIdValue) : std::string{};
            const std::string_view name = assignedName.empty() ? std::string_view(fallback) : assignedName;
            const float halfHeight = PlayerBody::HalfHeightAtStep(GetPlayerMotionState(_object).m_crouchStep);
            Vector3 center = _object.GetRenderTransform().m_position;
            center.y += halfHeight - PlayerBody::GetHalfHeight();
            // 画面内の胴体だけにRayを発行します。前フレームの可視状態や頭の可視性は使用しません。
            if (!ally && !IsNametagVisible(center, viewProjection, [&]()
                { return _runtime.GetNametagOcclusion().IsOccluded(cameraPosition, center); }))
            {
                return;
            }
            // 遮蔽の判定点は変えず、名前の描画位置だけを頭の動きに合わせます。
            const float visualHalf = PlayerPresentation::GetVisualHalfHeight(_runtime.GetVisualCrouchWeight(_object));
            const Vector3 head = center + Vector3{ 0.0f, 2.0f * visualHalf - halfHeight + 0.25f, 0.0f };
            DirectX::XMFLOAT2 headScreen;
            if (!ProjectNametagPoint(head, viewProjection, headScreen))
            {
                if (!ally || !ProjectNametagPoint(center, viewProjection, headScreen)) return;
            }
            const char* end = name.data() + name.size();
            const ImVec2 size = ImGui::CalcTextSize(name.data(), end);
            const ImVec2 position{ _viewport.Pos.x + headScreen.x * _viewport.Size.x - size.x * 0.5f,
                _viewport.Pos.y + (std::max)(0.0f, headScreen.y * _viewport.Size.y - size.y) };
            draw->AddText(ImVec2(position.x + 1.0f, position.y + 1.0f), IM_COL32(0, 0, 0, 255), name.data(), end);
            draw->AddText(position, ally ? IM_COL32(111, 215, 255, 255) : IM_COL32_WHITE, name.data(), end);
        });
    }

    void DrawDamageTotal(const HudDamageTotal& _total, const ImGuiViewport& _viewport)
    {
        if (_total.remainingSeconds <= 0.0f)
        {
            return;
        }

        auto* draw = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
        ImFont* font = ImGui::GetFont();
        const float scale = std::clamp(_viewport.Size.y / 720.0f, 0.75f, 1.6f);
        const float fontSize = 28.0f * scale;
        const auto label = std::to_string(_total.damage);
        const float labelWidth = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.c_str()).x;

        // 照準の右上に固定し、桁が増えても表示の中心を保つ。
        const float x = _viewport.Size.x * 0.5f + 52.0f * scale - labelWidth * 0.5f;
        const float y = _viewport.Size.y * 0.5f - 44.0f * scale;
        const ImVec2 position{
            _viewport.Pos.x + std::clamp(x, 0.0f, (std::max)(0.0f, _viewport.Size.x - labelWidth)),
            _viewport.Pos.y + std::clamp(y, 0.0f, (std::max)(0.0f, _viewport.Size.y - fontSize)) };

        const float alpha = ComputeHudFadeAlpha(_total.remainingSeconds, HudFeedbackState::DAMAGE_TOTAL_SECONDS, 0.28f);
        const int opacity = static_cast<int>(255.0f * alpha);
        const float outline = 1.5f * scale;
        const ImVec2 outlineOffsets[] = { { -outline, 0.0f }, { outline, 0.0f }, { 0.0f, -outline }, { 0.0f, outline } };
        for (const ImVec2& offset : outlineOffsets)
        {
            draw->AddText(font, fontSize, { position.x + offset.x, position.y + offset.y },
                IM_COL32(15, 10, 6, opacity), label.c_str());
        }
        draw->AddText(font, fontSize, position, IM_COL32(255, 207, 79, opacity), label.c_str());
    }

    /** @brief 外部レイアウトを読めない場合の最小HUDを生成します。 */
    UiLayout CreateFallbackLayout()
    {
        UiLayout layout;
        layout.m_scaleMode = UI_SCALE_MODE::PIXEL_PERFECT;
        UiElement clock;
        clock.m_name = "clock_text";
        clock.m_type = UI_ELEMENT_TYPE::TEXT;
        clock.m_anchor = UI_ANCHOR::TOP_CENTER;
        clock.m_pivot = { 0.5f, 0.0f };
        clock.m_offset = { 0.0f, 24.0f };
        clock.m_size = { 240.0f, 40.0f };
        clock.m_binding = UI_BINDING::MATCH_CLOCK;
        clock.m_fontScale = 1.8f;
        clock.m_textAlign = UI_TEXT_ALIGN::CENTER;
        layout.m_elements.push_back(clock);

        UiElement status = clock;
        status.m_name = "center_status";
        status.m_anchor = UI_ANCHOR::CENTER;
        status.m_pivot = { 0.5f, 0.5f };
        status.m_offset = {};
        status.m_size = { 560.0f, 40.0f };
        status.m_binding = UI_BINDING::CENTER_STATUS_TEXT;
        status.m_fontScale = 1.4f;
        layout.m_elements.push_back(status);

        UiElement hp;
        hp.m_name = "hp_bar_fill";
        hp.m_type = UI_ELEMENT_TYPE::BAR;
        hp.m_anchor = UI_ANCHOR::BOTTOM_LEFT;
        hp.m_pivot = { 0.0f, 1.0f };
        hp.m_offset = { 36.0f, -50.0f };
        hp.m_size = { 340.0f, 30.0f };
        hp.m_binding = UI_BINDING::HP_FRACTION;
        hp.m_tint = { 0.867f, 0.682f, 0.361f, 1.0f };
        hp.m_visibleStateMask = StateMask(HUD_STATE::ALIVE) | StateMask(HUD_STATE::DEAD);
        layout.m_elements.push_back(hp);
        return layout;
    }

    /** @brief スコアボード表をレイアウト矩形内へ描画します。 */
    // ワールドからキル・デス・勝者を集めて順位順に並べ、自分の行を強調して表へ表示します。
    void DrawScoreboard(const ClientRuntime& _runtime, const UiRect& _rect)
    {
        const ClientConnection* connection = _runtime.GetConnection();
        ClientId localClientId = INVALID_CLIENT_ID;
        if (connection != nullptr)
        {
            localClientId = connection->GetClientId();
        }
        const auto entries = MatchScoreHud::CollectScores(_runtime, localClientId);

        ImGui::SetNextWindowPos(_rect.m_min, ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(_rect.m_max.x - _rect.m_min.x, _rect.m_max.y - _rect.m_min.y), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.0f);
        const float scale = (std::min)((_rect.m_max.x - _rect.m_min.x) / 900.0f, (_rect.m_max.y - _rect.m_min.y) / 520.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f * scale, 52.0f * scale));
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings
            | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground;
        if (ImGui::Begin("Scoreboard HUD", nullptr, flags))
        {
            const float titleWidth = ImGui::CalcTextSize("SCOREBOARD").x;
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - titleWidth) * 0.5f);
            ImGui::TextUnformatted("SCOREBOARD");
            if (ImGui::BeginTable("ScoreboardTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
            {
                ImGui::TableSetupColumn("Player");
                ImGui::TableSetupColumn("Team");
                ImGui::TableSetupColumn("Kills");
                ImGui::TableSetupColumn("Deaths");
                ImGui::TableHeadersRow();
                for (const HudScoreboardEntry& entry : entries)
                {
                    ImGui::TableNextRow();
                    if (entry.m_isLocalPlayer)
                    {
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(112, 122, 72, 150));
                    }
                    ImGui::TableSetColumnIndex(0);
                    const char* winnerMarker = "";
                    if (entry.m_isMatchWinner)
                    {
                        winnerMarker = "* ";
                    }
                    const char* localMarker = "";
                    if (entry.m_isLocalPlayer)
                    {
                        localMarker = " (YOU)";
                    }
                    // 自分の行も名前を出し、(YOU) を添えて区別します。名前の未着時だけ P<ClientId> にします。
                    const std::string label = FormatHudPlayerLabel(entry.m_clientIdValue, INVALID_CLIENT_ID,
                        _runtime.GetPlayerDisplayName(entry.m_clientIdValue));
                    ImGui::Text("%s%s%s", winnerMarker, label.c_str(), localMarker);
                    ImGui::TableSetColumnIndex(1);
                    const auto team = _runtime.GetMatchStatus().GetTeam(entry.m_clientIdValue);
                    if (team != 0) ImGui::Text("%u", team);
                    else ImGui::TextUnformatted("-");
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%u", entry.m_killCount);
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%u", entry.m_deathCount);
                }
                ImGui::EndTable();
            }
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
}

/** @brief HUDレイアウトを読み込みます。 */
bool HudSystem::Initialize()
{
    if (!UiLayoutSerializer::Load("Data/UI/Hud.hkui", m_layout))
    {
        // 外部レイアウトがなくても、試合に必要な最小限の情報を表示します。
        m_layout = CreateFallbackLayout();
    }
    ResetTimer();
    m_isInitialized = true;
    return true;
}

/** @brief HUDと画像キャッシュを破棄します。 */
void HudSystem::Shutdown()
{
    m_uiRenderer.Clear();
    m_editLayout = nullptr;
    m_forcedState.reset();
    m_isInitialized = false;
}

/** @brief 接続セッション切替時にHUDの試合タイマー受信基準を破棄します。 */
// 接続・ClientId・Snapshot件数・受信した試合状態を初期化し、受信基準時刻を取り直します。
void HudSystem::ResetTimer()
{
    m_lastTimerConnection = nullptr;
    m_lastTimerClientId = INVALID_CLIENT_ID;
    m_lastSnapshotReceivedCount = 0;
    m_receivedRemainingMilliseconds = 0;
    m_receivedIsMatchStarted = false;
    m_receivedIsMatchPaused = false;
    m_receivedIsMatchEnded = false;
    m_remainingReceivedAt = std::chrono::steady_clock::now();
}

/**
 * @brief 新しいSnapshot値を検出して補間タイマーの基準を更新します。
 * @details 接続先・受信件数・試合値の変化を検出して値と受信時刻を保存し、切断時は基準を消します。
 * @param[in] _clientRuntime サーバー確定Snapshotを保持するクライアント実行状態です。
 */
void HudSystem::UpdateTimerBase(const ClientRuntime& _clientRuntime)
{
    const ClientConnection* connection = _clientRuntime.GetConnection();
    if (connection == nullptr || connection->GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED)
    {
        ResetTimer();
        return;
    }

    // 受信件数・接続相手・試合値を比較し、新しいSnapshotや再接続による基準の変化を検出します。
    const std::uint64_t count = connection->GetSnapshotReceivedCount();
    const ClientId clientId = connection->GetClientId();
    const std::uint32_t remainingMilliseconds = _clientRuntime.GetMatchRemainingMilliseconds();
    const bool isMatchStarted = _clientRuntime.IsMatchStarted();
    const bool isMatchPaused = _clientRuntime.IsMatchPaused();
    const bool isMatchEnded = _clientRuntime.IsMatchEnded();
    const bool isConnectionChanged = connection != m_lastTimerConnection;
    const bool isClientChanged = clientId != m_lastTimerClientId;
    const bool isSnapshotCounterReset = count < m_lastSnapshotReceivedCount;
    const bool isMatchValueChanged = remainingMilliseconds != m_receivedRemainingMilliseconds
        || isMatchStarted != m_receivedIsMatchStarted
        || isMatchPaused != m_receivedIsMatchPaused
        || isMatchEnded != m_receivedIsMatchEnded;
    if (!isConnectionChanged && !isClientChanged && !isSnapshotCounterReset
        && count == m_lastSnapshotReceivedCount && !isMatchValueChanged)
    {
        return;
    }

    // 変化を検出したときだけ受信値と基準時刻を更新し、Snapshot間はその時刻から表示用の残り時間を減らします。
    m_lastTimerConnection = connection;
    m_lastTimerClientId = clientId;
    m_lastSnapshotReceivedCount = count;
    m_receivedRemainingMilliseconds = remainingMilliseconds;
    m_receivedIsMatchStarted = isMatchStarted;
    m_receivedIsMatchPaused = isMatchPaused;
    m_receivedIsMatchEnded = isMatchEnded;
    m_remainingReceivedAt = std::chrono::steady_clock::now();
}

/** @brief 現在のクライアント状態をHUDへ描画します。 */
// 受信したHP・弾薬・試合状態に補間した残り時間と戦闘通知を組み合わせ、レイアウトへ渡して描画します。
void HudSystem::Render(const ClientRuntime& _runtime, bool _isMenuOverlayVisible, float _topInset)
{
    if (!m_isInitialized || ImGui::GetCurrentContext() == nullptr)
    {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (viewport == nullptr)
    {
        return;
    }
    UpdateTimerBase(_runtime);
    // 表示していない間も記録を続け、メニューを閉じた直後から直近の値を示します。
    if (const ClientConnection* active = _runtime.GetConnection();
        active != nullptr && active->GetState() == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        m_lossWindow.Update(now, active->GetSnapshotReceivedCount(), active->GetSnapshotLostCount());
    }
    else
    {
        m_lossWindow.Reset();
    }

    // 設定中も時計と通信統計は更新し、設定パネルに重なる試合用HUDの描画だけを止める。
    if (_runtime.IsSettingsOpen())
    {
        return;
    }

    // 接続状態と自分の確定Snapshotから待機・生存・死亡・終了のHUD状態を選びます。
    const ClientConnection* connection = _runtime.GetConnection();
    const PlayerStateSnapshot* player = _runtime.GetLocalPlayerSnapshot();
    CLIENT_CONNECTION_STATE connectionState = CLIENT_CONNECTION_STATE::DISCONNECTED;
    if (connection != nullptr)
    {
        connectionState = connection->GetState();
    }
    PLAYER_LIFE_STATE lifeState = PLAYER_LIFE_STATE::ALIVE;
    if (player != nullptr)
    {
        lifeState = player->m_lifeState;
    }
    const HUD_STATE actualState = _runtime.IsMatchEnded() && player != nullptr ? HUD_STATE::MATCH_ENDED :
        ResolveHudState(connectionState, _runtime.IsMatchStarted(), _runtime.IsMatchEnded(), player != nullptr, lifeState);
    const bool spectating = actualState == HUD_STATE::DEAD && IsValidClientId(_runtime.GetSpectatedClientId());
    const HUD_STATE state = m_forcedState.value_or(spectating ? HUD_STATE::SPECTATING : actualState);

    UiDrawContext context;
    context.m_screenSize = viewport->WorkSize;
    context.m_originOffset = viewport->WorkPos;
    context.m_topInset = _topInset;
    context.m_currentState = state;
    context.m_isMenuOverlayVisible = _isMenuOverlayVisible && m_editLayout == nullptr;
    context.m_isScoreboardVisible = !context.m_isMenuOverlayVisible
        && (_runtime.IsScoreboardHeld() || state == HUD_STATE::MATCH_ENDED);
    context.m_usesModeScoreboard = _runtime.GetMatchStatus().mode != 0 && m_editLayout == nullptr;

    // レイアウト編集時は見本値を使い、通常プレイ時は受信した確定値と通知を表示へ渡します。
    if (m_editLayout != nullptr)
    {
        context.m_hpFraction = std::clamp(static_cast<float>(m_mockValues.m_hp) / static_cast<float>(PlayerState::MAX_HP), 0.0f, 1.0f);
        context.m_hpText = std::format("HP {} / {}", m_mockValues.m_hp, PlayerState::MAX_HP);
        context.m_ammoText = std::format("AMMO {} / {}", m_mockValues.m_ammo, AmmoTuning::MAGAZINE_SIZE);
        context.m_reloadFraction = std::clamp(m_mockValues.m_reloadFraction, 0.0f, 1.0f);
        context.m_isReloadActive = m_mockValues.m_isReloading;
        context.m_clockText = "TIME " + FormatHudClock(m_mockValues.m_clockMilliseconds);
        context.m_centerText = m_mockValues.m_centerText;
        context.m_resultText = m_mockValues.m_resultText;
        if (m_mockValues.m_showCombatFeedback)
        {
            // 配置を調整できるよう、戦闘フィードバックの見本を常に表示します。
            context.m_hitMarkerIntensity = 1.0f;
            context.m_damageIndicators = { UiDamageIndicatorView{ 135.0f, 1.0f }, UiDamageIndicatorView{ -60.0f, 0.5f } };
            context.m_killFeedLines = {
                UiKillFeedLine{ "YOU", "P3", true, false, 1.0f },
                UiKillFeedLine{ "P4", "P2", false, false, 1.0f },
                UiKillFeedLine{ "", "P5", false, false, 0.6f } };
        }
    }
    else
    {
        // 次のSnapshotが届くまでの経過時間を差し引いてタイマーを滑らかに進め、停止・終了時は受信値を維持します。
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_remainingReceivedAt);
        const std::uint32_t remaining = ResolveHudClockRemainingMilliseconds(
            m_receivedRemainingMilliseconds,
            static_cast<std::uint64_t>((std::max)(elapsed.count(), std::int64_t{ 0 })),
            _runtime.IsMatchStarted(),
            _runtime.IsMatchPaused(),
            _runtime.IsMatchEnded());
        if (_runtime.IsMatchStarted())
        {
            context.m_clockText = "TIME " + FormatHudClock(remaining);
        }
        else
        {
            context.m_clockText = "TIME --:--";
        }
        // 自分のHP・弾薬・リロード残り時間を文字列とゲージへ変換します。ゲーム状態そのものはここで変更しません。
        if (player != nullptr)
        {
            context.m_hpFraction = std::clamp(static_cast<float>(player->m_hp) / static_cast<float>(PlayerState::MAX_HP), 0.0f, 1.0f);
            context.m_hpText = std::format("HP {} / {}", player->m_hp, PlayerState::MAX_HP);
            context.m_ammoText = std::format("AMMO {} / {}", player->m_currentAmmo, AmmoTuning::MAGAZINE_SIZE);
            context.m_reloadFraction = std::clamp(1.0f - static_cast<float>(player->m_reloadRemainingMilliseconds) / RELOAD_DURATION_MILLISECONDS, 0.0f, 1.0f);
            context.m_isReloadActive = player->m_isReloading;
        }
        if (state == HUD_STATE::DISCONNECTED)
        {
            context.m_centerText = "DISCONNECTED";
        }
        else if (state == HUD_STATE::CONNECTING)
        {
            context.m_centerText = "CONNECTING...";
        }
        else if (state == HUD_STATE::WAITING_FOR_MATCH)
        {
            context.m_centerText = "WAITING FOR MATCH START";
            if (MatchTuning::IsStartCountdown(
                _runtime.IsMatchStarted(), _runtime.IsMatchEnded(), m_receivedRemainingMilliseconds))
            {
                // サーバーの未開始状態を維持したまま、配信された残り秒数だけを表示する。
                context.m_centerText = std::format("MATCH STARTS IN {}",
                    (m_receivedRemainingMilliseconds + 999U) / 1000U);
            }
        }
        else if (_runtime.IsMatchPaused())
        {
            context.m_centerText = "MATCH PAUSED";
        }
        else if (state == HUD_STATE::DEAD && player != nullptr)
        {
            if (_runtime.GetMatchStatus().mode == 5 || player->m_respawnRemainingMilliseconds == 0)
                context.m_centerText = "ELIMINATED";
            else
                context.m_centerText = std::format("RESPAWN IN {}", (player->m_respawnRemainingMilliseconds + 999U) / 1000U);
        }
        if (state == HUD_STATE::MATCH_ENDED && player != nullptr)
        {
            if (_runtime.IsTeamMatchDraw())
            {
                context.m_resultText = "DRAW";
            }
            else if (player->m_isMatchWinner)
            {
                context.m_resultText = "VICTORY";
            }
            else
            {
                context.m_resultText = "DEFEAT";
            }
        }

        // 確定通知から保持した命中・被弾方向を描画用データへ変換し、寿命に応じた透明度を付けます。
        ClientId localClientId = INVALID_CLIENT_ID;
        if (connection != nullptr)
        {
            localClientId = connection->GetClientId();
        }
        context.m_hitMarkerIntensity = m_feedback.GetHitMarkerIntensity();
        context.m_isKillHitMarker = m_feedback.IsKillMarker();
        for (const HudDamageIndicator& indicator : m_feedback.GetDamageIndicators())
        {
            context.m_damageIndicators.push_back(UiDamageIndicatorView{
                indicator.m_angleDegrees,
                ComputeHudFadeAlpha(indicator.m_remainingSeconds, HudFeedbackState::DAMAGE_INDICATOR_SECONDS, 0.5f) });
        }
        // 新しい撃破を上に並べます。
        const auto& killFeed = m_feedback.GetKillFeed();
        for (auto entry = killFeed.rbegin(); entry != killFeed.rend(); ++entry)
        {
            std::string killerLabel;
            if (IsValidClientId(entry->m_killerClientId))
            {
                killerLabel = FormatHudPlayerLabel(entry->m_killerClientId, localClientId,
                    _runtime.GetPlayerDisplayName(entry->m_killerClientId));
            }
            context.m_killFeedLines.push_back(UiKillFeedLine{
                killerLabel,
                FormatHudPlayerLabel(entry->m_victimClientId, localClientId,
                    _runtime.GetPlayerDisplayName(entry->m_victimClientId)),
                IsValidClientId(entry->m_killerClientId) && entry->m_killerClientId == localClientId,
                entry->m_victimClientId == localClientId,
                ComputeHudFadeAlpha(entry->m_remainingSeconds, HudFeedbackState::KILL_FEED_SECONDS, 0.6f) });
        }
    }

    m_lastDrawContext = context;
    if (m_editLayout == nullptr && !_isMenuOverlayVisible && actualState == HUD_STATE::ALIVE
        && _runtime.GetGamePhase() == CLIENT_GAME_PHASE::PLAYING && !_runtime.IsMatchPaused()
        && _runtime.GetInputMode() == CLIENT_INPUT_MODE::GAMEPLAY)
    {
        DrawPlayerNametags(_runtime, *viewport);
        if (!context.m_isScoreboardVisible)
        {
            DrawDamageTotal(m_feedback.GetDamageTotal(), *viewport);
        }
    }
    const UiLayout& layout = GetActiveLayout();
    // ポーズ画面は試合情報をメニュー内に表示する。タイマーやHPの枠を手前に重ねない。
    if (!context.m_isMenuOverlayVisible)
    {
        m_uiRenderer.Draw(layout, context);
    }
    if (m_editLayout == nullptr && !context.m_isMenuOverlayVisible && !context.m_isScoreboardVisible
        && actualState == HUD_STATE::ALIVE && !_runtime.IsMatchPaused()
        && _runtime.GetInputMode() == CLIENT_INPUT_MODE::GAMEPLAY)
    {
        DrawInputWarning(_runtime.GetInputConfirmationState(), *viewport, _topInset);
    }
    if (!context.m_isMenuOverlayVisible && m_editLayout == nullptr)
    {
        const auto& match = _runtime.GetMatchStatus();
        if (match.mode == 5)
        {
            BattleRoyaleMap::DrawAliveCount(match, *viewport, _topInset);
        }
        else if (match.mode != 0)
        {
            const auto* clock = FindUiElement(layout, "clock_badge");
            if (!clock) clock = FindUiElement(layout, "clock_text");
            if (clock) MatchScoreHud::DrawTeamTotals(match,
                m_uiRenderer.ResolveElementRect(layout, *clock, context), *viewport);
        }
        // 左上に最前面描画するマップと通信表示は、F3の操作欄を覆わないようにします。
        const bool showCornerHud = !_runtime.IsBuiltInDebugGuiVisible();
        if (showCornerHud && player != nullptr && !context.m_isScoreboardVisible && actualState != HUD_STATE::MATCH_ENDED)
        {
            auto mapPlayer = *player;
            const auto& camera = _runtime.GetRenderSystem().GetCamera();
            if (const auto* observed = _runtime.GetSpectatedPlayerObject())
                mapPlayer.m_position = observed->GetRenderTransform().m_position;
            std::vector<ImVec2> teammates;
            if (match.mode > 0 && match.mode < 5 && match.ownTeam != 0)
            {
                _runtime.GetWorld().ForEachObject([&](const GameObject& object) {
                    const auto* state = GetPlayerState(object);
                    if (state && state->m_lifeState == PLAYER_LIFE_STATE::ALIVE &&
                        state->m_clientIdValue != player->m_clientIdValue &&
                        match.GetTeam(state->m_clientIdValue) == match.ownTeam)
                    {
                        const auto& position = object.GetRenderTransform().m_position;
                        teammates.emplace_back(position.x, position.z);
                    }
                });
            }
            m_battleRoyaleMap.Draw(match, mapPlayer, camera, *viewport,
                _runtime.IsBattleRoyaleMapOpen(), _topInset, teammates);
        }
        if (spectating) MatchScoreHud::DrawSpectator(_runtime, *viewport);
        if (showCornerHud && connection != nullptr && connectionState == CLIENT_CONNECTION_STATE::CONNECTED
            && !context.m_isScoreboardVisible && actualState != HUD_STATE::MATCH_ENDED
            && !_runtime.IsBattleRoyaleMapOpen())
        {
            DrawNetworkStatus(*connection, m_lossWindow.GetLossPercent(), *viewport, _topInset);
        }
    }
    const UiElement* scoreboard = FindUiElement(layout, "scoreboard_bg");
    if (context.m_isScoreboardVisible && scoreboard != nullptr)
    {
        const auto rect = m_uiRenderer.ResolveElementRect(layout, *scoreboard, context);
        if (context.m_usesModeScoreboard)
            MatchScoreHud::DrawBoard(_runtime, rect);
        else DrawScoreboard(_runtime, rect);
    }
}

/** @brief 戦闘フィードバックの状態を取得します。 */
// 命中・撃破・被弾通知の表示状態を保持するオブジェクトを変更可能な参照で返します。
HudFeedbackState& HudSystem::GetFeedback() { return m_feedback; }
/** @brief 戦闘フィードバックを経過時間だけ減衰させます。 */
// 経過秒数をHudFeedbackStateへ渡し、各通知を減衰・終了させます。
void HudSystem::UpdateFeedback(float _deltaSeconds) { m_feedback.Update(_deltaSeconds); }

/** @brief HKGameが所有するレイアウトで編集セッションを開始します。 */
void HudSystem::BeginEditSession(UiLayout* _layout) { m_editLayout = _layout; }
/** @brief 編集セッションを終了して製品レイアウトへ戻します。 */
void HudSystem::EndEditSession()
{
    m_editLayout = nullptr;
    m_forcedState.reset();
}
/** @brief 編集中に表示するHUD状態を設定します。 */
void HudSystem::SetForcedState(std::optional<HUD_STATE> _state) { m_forcedState = _state; }
/** @brief 編集中に表示するHUD値を設定します。 */
void HudSystem::SetMockValues(const HudMockValues& _mock) { m_mockValues = _mock; }
/** @brief 現在描画対象のレイアウトを取得します。 */
const UiLayout& HudSystem::GetActiveLayout() const
{
    if (m_editLayout != nullptr)
    {
        return *m_editLayout;
    }
    return m_layout;
}
/** @brief 選択オーバーレイ用の共通描画器を取得します。 */
UiRenderer& HudSystem::GetUiRenderer() { return m_uiRenderer; }
/** @brief 最後にHUDへ渡した描画値を取得します。 */
const UiDrawContext& HudSystem::GetLastDrawContext() const { return m_lastDrawContext; }

/** @brief 指定要素の回転前スクリーン矩形を取得します。 */
UiRect HudSystem::GetElementScreenRect(int _index)
{
    const UiLayout& layout = GetActiveLayout();
    if (_index < 0 || static_cast<std::size_t>(_index) >= layout.m_elements.size())
    {
        return {};
    }
    return m_uiRenderer.ResolveElementRect(layout, layout.m_elements[static_cast<std::size_t>(_index)], m_lastDrawContext);
}

/** @brief 指定要素の回転済み四隅を取得します。 */
bool HudSystem::GetElementScreenCorners(int _index, ImVec2 _outCorners[4])
{
    const UiLayout& layout = GetActiveLayout();
    if (_outCorners == nullptr || _index < 0 || static_cast<std::size_t>(_index) >= layout.m_elements.size())
    {
        return false;
    }
    const UiElement& element = layout.m_elements[static_cast<std::size_t>(_index)];
    const UiRect rect = GetElementScreenRect(_index);
    GetRotatedRectCorners(rect, element.m_pivot, element.m_rotationDegrees, _outCorners);
    return true;
}

/** @brief スクリーン点にある最前面の表示要素を取得します。 */
int HudSystem::HitTestTopmost(ImVec2 _screenPoint) const
{
    const UiLayout& layout = GetActiveLayout();
    for (std::size_t reverseIndex = layout.m_elements.size(); reverseIndex > 0; --reverseIndex)
    {
        const std::size_t index = reverseIndex - 1;
        const UiElement& element = layout.m_elements[index];
        if (!IsUiElementVisible(element, m_lastDrawContext))
        {
            continue;
        }
        ImVec2 corners[4]{};
        if (!const_cast<HudSystem*>(this)->GetElementScreenCorners(static_cast<int>(index), corners))
        {
            continue;
        }
        float previousCross = 0.0f;
        bool isInside = true;
        for (int cornerIndex = 0; cornerIndex < 4; ++cornerIndex)
        {
            const ImVec2 first = corners[cornerIndex];
            const ImVec2 second = corners[(cornerIndex + 1) % 4];
            const float cross = (second.x - first.x) * (_screenPoint.y - first.y) - (second.y - first.y) * (_screenPoint.x - first.x);
            if (std::abs(cross) <= 0.0001f)
            {
                continue;
            }
            // 辺ごとの向きが揃わない点は、回転した矩形の外側です。
            if (previousCross != 0.0f && (cross > 0.0f) != (previousCross > 0.0f))
            {
                isInside = false;
                break;
            }
            previousCross = cross;
        }
        if (isInside)
        {
            return static_cast<int>(index);
        }
    }
    return -1;
}

/** @brief 指定要素が現在の描画状態で表示中かつ操作対象かを確認します。 */
bool HudSystem::IsElementInteractable(int _index) const
{
    const UiLayout& layout = GetActiveLayout();
    if (_index < 0 || static_cast<std::size_t>(_index) >= layout.m_elements.size())
    {
        return false;
    }
    return IsUiElementVisible(layout.m_elements[static_cast<std::size_t>(_index)], m_lastDrawContext);
}

