#include "ClientRuntime.h"
#include "HKClientRuntime/Presentation/UI/Frontend/FrontendWidgets.h"
#include "HKClientRuntime/Application/Profile/ClientProfileStore.h"
#include "HKClientRuntime/Presentation/Player/Rendering/PlayerRendererComponent.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "13-Render/Core/SkinnedModelInstance.h"
#include "13-Render/Core/Model.h"
#include "02-Debug/Logger.h"
#include "08-Platform/DataPathResolver.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <format>
#include <imgui.h>

namespace
{
    // 同梱したCrosswindの3対3の試合と一対のカット表。位置はリプレイのワールド座標。
    constexpr char TITLE_MATCH_ID[] = "8414ac7dd22802cb6f27488564f2b3a0";
    struct TitleCut
    {
        float start, length, speed;
        Vector3 eyeFrom, eyeTo, focusFrom, focusTo;
    };
    constexpr std::array<TitleCut, 5> TITLE_CUTS{{
        {69.46f, 2.9f, .91f, {5.99f,1.39f,-14.16f}, {5.47f,1.52f,-14.91f},
            {1.71f,1.10f,-13.61f}, {1.97f,1.12f,-13.27f}},
        {76.15f, 2.6f, 1.0f, {25.82f,1.33f,-4.72f}, {25.16f,1.19f,-2.80f},
            {21.23f,1.15f,-2.02f}, {22.26f,1.12f,-2.02f}},
        {79.95f, 2.4f, 1.0f, {22.10f,1.49f,-6.64f}, {23.36f,1.46f,-6.50f},
            {21.18f,1.15f,-2.42f}, {22.03f,1.13f,-2.31f}},
        {141.68f, 2.3f, 1.0f, {-23.51f,1.35f,5.84f}, {-22.74f,1.59f,5.39f},
            {-17.99f,1.15f,5.32f}, {-18.17f,1.18f,5.17f}},
        {143.98f, 2.0f, 1.0f, {-20.15f,1.36f,9.36f}, {-18.36f,1.24f,9.71f},
            {-18.02f,1.14f,5.41f}, {-17.96f,1.07f,5.50f}},
    }};

    /** @brief カットの始点と終点で滑らかに減速する三次曲線で、視点と注視点を動かします。 */
    void SetTitleView(const TitleCut& cut, float seconds, DirectX::XMFLOAT3& eye, float& yaw, float& pitch)
    {
        const float u = seconds / cut.length;
        const float t = u * u * (3.0f - 2.0f * u);
        const auto position = Vector3::Lerp(cut.eyeFrom, cut.eyeTo, t);
        const auto direction = Vector3::Lerp(cut.focusFrom, cut.focusTo, t) - position;
        eye = position;
        yaw = DirectX::XMConvertToDegrees(std::atan2(direction.x, direction.z));
        pitch = DirectX::XMConvertToDegrees(std::atan2(direction.y, std::hypot(direction.x, direction.z)));
    }

    /** @brief 履歴の参加日時を、この端末の現地日時に変換します。 */
    std::string LocalMatchTime(std::uint64_t seconds)
    {
        const std::time_t timestamp = static_cast<std::time_t>(seconds);
        std::tm local{};
        char buffer[32]{};
        if (localtime_s(&local, &timestamp) || !std::strftime(buffer, sizeof(buffer), "%Y/%m/%d %H:%M", &local))
            return {};
        return buffer;
    }

    /** @brief 経過秒数をタイムライン用の分・秒表示に変換します。 */
    std::string ReplayClock(float seconds)
    {
        const int whole = static_cast<int>(seconds);
        return std::format("{}:{:02}", whole / 60, whole % 60);
    }

    /** @brief 次の操作が右端に収まる場合だけ同じ行に置きます。 */
    void ContinueReplayRow(float width)
    {
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <=
            ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
            ImGui::SameLine();
    }

    /** @brief マウス・キーボードのシーク操作を保ち、経過部分を金色の時間軸で表示します。 */
    void DrawReplayTimeline(float& seconds, float duration)
    {
        const auto time = ReplayClock(seconds) + " / " + ReplayClock(duration);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(time.c_str());
        ContinueReplayRow(100.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32(0, 0, 0, 0));
        ImGui::SliderFloat("##ReplayTime", &seconds, 0.0f, duration, "", ImGuiSliderFlags_NoInput);
        ImGui::PopStyleColor(5);
        const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        const float inset = 2.0f + ImGui::GetStyle().GrabMinSize * 0.5f;
        const float x0 = lo.x + inset, x1 = (std::max)(x0, hi.x - inset);
        const float y = (lo.y + hi.y) * 0.5f;
        const float x = std::lerp(x0, x1, duration > 0 ? seconds / duration : 0.0f);
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddLine({x0,y}, {x1,y}, IM_COL32(102, 111, 91, 255), 4.0f);
        draw->AddLine({x0,y}, {x,y}, FrontendWidgets::ACCENT_COLOR, 4.0f);
        draw->AddCircleFilled({x,y}, 6.0f, ImGui::IsItemActive() || ImGui::IsItemHovered()
            ? IM_COL32_WHITE : FrontendWidgets::ACCENT_COLOR);
    }

    /** @brief 位置差と記録された操作から表示クリップを選び、シーク位置の姿勢に合わせます。 */
    void PosePlayer(ModelRendererComponent& renderer, const MatchReplay::Player& player,
        const MatchReplay::Player* next, float interval, float seconds, float crouchWeight)
    {
        auto* skin = renderer.Skin();
        if (!skin) return;
        PlayerAnimInput motion;
        motion.m_isReloading = (player.flags & 1) != 0;
        motion.m_isAiming = (player.flags & (2 | 32)) != 0;
        motion.m_isGrounded = (player.flags & 4) != 0;
        motion.m_isCrouching = (player.flags & 64) != 0;
        if (next && interval > 0 && next->spawnEpoch == player.spawnEpoch && next->life == player.life)
        {
            const float vx = (next->x - player.x) / interval;
            const float vz = (next->z - player.z) / interval;
            const float yaw = DirectX::XMConvertToRadians(player.yaw);
            motion.m_horizontalSpeed = std::hypot(vx, vz);
            motion.m_forwardSpeed = vx * std::sin(yaw) + vz * std::cos(yaw);
            motion.m_strafeSpeed = vx * std::cos(yaw) - vz * std::sin(yaw);
            motion.m_verticalVelocity = (next->y - player.y) / interval;
        }
        const auto pose = PlayerAnimationResolver::Resolve(motion);
        // 本編と同じクリップ選択を使い、素材にない短いアクションで直前の走行姿勢を固定しない。
        const auto* model = renderer.GetModel().get();
        for (const auto candidate : PlayerAnimationResolver::BuildFallbackChain(pose.m_clip))
        {
            const std::string name(candidate);
            if (!model->FindClip(name)) continue;
            if (skin->GetCurrentClipName() != name) renderer.PlayClip(name, true);
            break;
        }
        auto presentation = renderer.GetPresentation();
        const float ikWeight = PlayerAnimationResolver::ResolveCrouchIKWeight(
            crouchWeight, motion.m_isGrounded, motion.m_jumpPhase, skin->GetCurrentClipName());
        presentation.m_heightScale = skin->SetCrouchWeight(ikWeight)
            ? 1.0f : PlayerPresentation::GetVisualHalfHeight(ikWeight) / PlayerBody::GetHalfHeight();
        renderer.SetPresentation(presentation);
        const auto right = Vector3::TransformNormal(Vector3{1, 0, 0}, DirectX::SimpleMath::Matrix::CreateRotationY(
            -DirectX::XMConvertToRadians(renderer.GetPresentation().m_yawOffsetDegrees)));
        skin->SetUpperBodyAimPitchDegrees(player.pitch, right);
        // 同一モデルを複数表示しても全員の歩行周期が揃わないようにする。
        skin->SetTime(seconds + .163 * (player.clientId % 10));
    }
}

/** @brief 通信や個人の試合履歴を使わず、タイトル用の試合を初回だけ読み込みます。 */
void ClientRuntime::UpdateTitleReplay(float deltaTime)
{
    if (m_isTitleReplayUnavailable) return;
    if (!m_replay)
    {
        auto replay = std::make_unique<MatchReplay>();
        const auto path = DataPathResolver::Resolve("Data/UI/Title/Crosswind.hkreplay");
        if (!MatchReplay::Load(path, TITLE_MATCH_ID, *replay, m_replayStatus) ||
            replay->Duration() < TITLE_CUTS.back().start + TITLE_CUTS.back().length)
        {
            Logger::Warning("[Title] Could not load Crosswind.hkreplay. Using the menu background.");
            m_isTitleReplayUnavailable = true;
            m_replayStatus.clear();
            return;
        }
        m_titleCutIndex = 0;
        m_titleCutTime = 0.0f;
        OpenReplayWorld(std::move(replay));
    }
    UpdateReplay(deltaTime);
}

/** @brief 再生専用ワールドと通信を閉じ、元のカメラと照明に戻します。 */
void ClientRuntime::CloseReplay()
{
    m_replayDownload.reset();
    m_replayRequest.clear();
    m_replayMatch.clear();
    m_replay.reset();
    m_replayWorld.reset();
    m_replayActors.clear();
    m_replayAnimationStates.clear();
    if (m_beforeReplayCamera)
    {
        m_shotTraceEffects.Clear();
        m_renderSystem.GetCamera() = *m_beforeReplayCamera;
        m_renderSystem.SetSceneLighting(m_beforeReplayLighting);
        m_beforeReplayCamera.reset();
    }
    m_isReplayOpen = false;
    m_isReplayPreparing = false;
    m_isReplayPlaying = false;
    m_replayStatus.clear();
}

/** @brief 参加履歴と読み込み状態を、タイトルと共通の背景・操作部品で表示します。 */
void ClientRuntime::RenderReplayLibrary()
{
    auto* viewport = ImGui::GetMainViewport();
    const ImVec2 pos = viewport->Pos, size = viewport->Size;
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(pos, {pos.x + size.x, pos.y + size.y}, false);
    FrontendWidgets::DrawBackground(*draw, pos, size, static_cast<float>(ImGui::GetTime()));
    draw->PopClipRect();

    constexpr float margin = 20.0f;
    const float width = std::clamp(size.x - 2 * margin, 1.0f, 940.0f);
    const float left = pos.x + (size.x - width) * 0.5f;
    ImGui::SetCursorScreenPos({left, pos.y + 26.0f});
    if (FrontendWidgets::Button("タイトルへ", 118.0f, FrontendWidgets::BUTTON_KIND::BACK))
    {
        CloseReplay();
        return;
    }
    ImGui::SameLine(0.0f, 20.0f);
    FrontendWidgets::Heading("試合リプレイ", 32.0f);
    ImGui::SetCursorScreenPos({left, pos.y + 90.0f});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(24, 31, 25, 246));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(107, 115, 83, 190));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {20.0f, 16.0f});
    ImGui::SetNextWindowSizeConstraints({width, 1.0f}, {width, (std::max)(1.0f, size.y - 90.0f - margin)});
    ImGui::BeginChild("##ReplayLibrary", {width, 0},
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
    FrontendWidgets::Heading("参加した試合", 24.0f);
    FrontendWidgets::AccentRule(72.0f);
    if (m_replayDownload || m_isReplayPreparing)
    {
        FrontendWidgets::Spinner(9.0f, static_cast<float>(ImGui::GetTime()));
        ImGui::SameLine();
        ImGui::TextWrapped("%s", m_replayStatus.c_str());
    }
    else
    {
        if (!m_historyProfile || !m_historyProfile->IsReady())
            FrontendWidgets::Caption("ゲストの参加履歴は、この起動中だけ表示されます。");
        if (!m_replayHistory.GetError().empty())
            FrontendWidgets::Caption(m_replayHistory.GetError().c_str(), FrontendWidgets::ERROR_TEXT_COLOR);
        if (!m_replayStatus.empty())
            FrontendWidgets::Caption(m_replayStatus.c_str(), FrontendWidgets::ERROR_TEXT_COLOR);

        bool any = false;
        for (const auto& entry : m_replayHistory.GetEntries())
        {
            if (entry.lobbyUrl != m_replayLobbyUrl) continue;
            any = true;
            ImGui::PushID(entry.matchId.c_str());
            ImGui::Separator();
            const auto date = LocalMatchTime(entry.unixSeconds);
            // 古い履歴にはマップ名がないため、試合IDでも記録を識別できます。
            const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
            ImGui::BeginGroup();
            FrontendWidgets::Heading(entry.mapName.empty() ? entry.matchId.c_str() : entry.mapName.c_str(), 22.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", entry.matchId.c_str());
            FrontendWidgets::Caption(date.c_str());
            ImGui::EndGroup();
            const float groupEnd = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
            if (right - groupEnd >= 110.0f) ImGui::SameLine(right - 100.0f);
            const bool play = FrontendWidgets::Button("再生", 100.0f, FrontendWidgets::BUTTON_KIND::PRIMARY, 36.0f);
            ImGui::PopID();
            if (!play) continue;
            LobbyClient::TcpSettings settings;
            settings.lanHost = m_replayLanHost;
            m_replayDownload = std::make_unique<LobbyClient>(m_replayLobbyUrl, settings);
            m_replayMatch = entry.matchId;
            m_replayRequest = entry.RequestPayload();
            m_replayOwner = entry.clientId;
            m_replayStatus = "ロビーへ接続中…";
            m_replayDownload->Submit(LobbyClient::Command::Open, m_userName);
            break;
        }
        if (!any) FrontendWidgets::Caption("このロビーで参加した試合はまだありません。試合が終わると、ここから見直せます。");
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

/** @brief 映像下部の操作バーに、再生位置・速度・カメラ切り替えを表示します。 */
void ClientRuntime::RenderReplayControls()
{
    using FrontendWidgets::BUTTON_KIND;
    if (FrontendWidgets::Button("一覧へ", 94.0f, BUTTON_KIND::BACK, 36.0f))
    {
        CloseReplay();
        m_isReplayOpen = true;
        return;
    }
    ContinueReplayRow(96.0f);
    if (FrontendWidgets::Button(m_isReplayPlaying ? "一時停止" : "再生", 96.0f, BUTTON_KIND::PRIMARY, 36.0f))
    {
        if (m_replayTime >= m_replay->Duration()) m_replayTime = 0;
        m_isReplayPlaying = !m_isReplayPlaying;
    }
    ContinueReplayRow(108.0f);
    if (FrontendWidgets::Button(std::format("速度 {:g}倍###ReplaySpeed", m_replaySpeed).c_str(), 108.0f, BUTTON_KIND::SECONDARY, 36.0f))
        m_replaySpeed = m_replaySpeed >= 4.0f ? 0.5f : m_replaySpeed * 2.0f;
    ContinueReplayRow(190.0f);
    const auto player = m_replay->names.find(m_replayPlayer);
    const auto view = player == m_replay->names.end() ? std::string("俯瞰") : player->second;
    if (FrontendWidgets::Button(("視点  " + view + "###ChangeView").c_str(), 190.0f, BUTTON_KIND::SECONDARY, 36.0f))
        ImGui::OpenPopup("##ReplayViews");
    ImGui::SetNextWindowSizeConstraints({208, 0}, {280, (std::max)(90.0f, ImGui::GetMainViewport()->Size.y * 0.55f)});
    if (ImGui::BeginPopup("##ReplayViews"))
    {
        const auto choose = [&](std::uint32_t id, const std::string& label)
        {
            ImGui::PushID(static_cast<int>(id));
            if (FrontendWidgets::Button(label.c_str(), -1.0f, id == m_replayPlayer ? BUTTON_KIND::PRIMARY : BUTTON_KIND::SECONDARY, 34.0f))
            {
                m_replayPlayer = id;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        };
        choose(0, "俯瞰");
        for (const auto& [id, name] : m_replay->names)
            choose(id, id == m_replayOwner ? name + "（自分）" : name);
        ImGui::EndPopup();
    }
    if (!m_replayPlayer)
    {
        ContinueReplayRow(230.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("俯瞰高度");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(145.0f);
        ImGui::SliderFloat("##ReplayHeight", &m_replayHeight, 6.0f, 900.0f, "%.0f m", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
    }
    DrawReplayTimeline(m_replayTime, m_replay->Duration());
    ImGui::TextWrapped("%s   /   %s", m_replay->map.m_name.c_str(), m_replayStatus.empty()
        ? "右ドラッグで移動   選手をクリックして一人称視点" : m_replayStatus.c_str());
}

/** @brief 履歴または映像用の操作バーを開き、俯瞰では選手の選択とカメラ移動も受け付けます。 */
void ClientRuntime::RenderReplayPanel()
{
    auto* viewport = ImGui::GetMainViewport();
    const bool watching = m_replayWorld && !m_isReplayPreparing;
    FrontendWidgets::SetAudio(&m_clientAudio);
    m_frontendTextures.BeginFrame();
    FrontendWidgets::SetTextures(&m_frontendTextures);
    FrontendWidgets::PushStyle();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, watching ? ImVec2(16, 8) : ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10, 6));
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowPos({viewport->Pos.x, viewport->Pos.y + (watching ? viewport->Size.y : 0.0f)},
        ImGuiCond_Always, {0, watching ? 1.0f : 0.0f});
    ImGui::SetNextWindowSize({viewport->Size.x, watching ? 0.0f : viewport->Size.y});
    const float maxHeight = (std::max)(1.0f, viewport->Size.y * 0.5f);
    if (watching) ImGui::SetNextWindowSizeConstraints({viewport->Size.x, 1}, {viewport->Size.x, maxHeight});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(20, 27, 22, 246));
    ImGui::Begin(watching ? "##ReplayTransport" : "##ReplayBrowser", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
    const float panelTop = ImGui::GetWindowPos().y;
    if (watching)
    {
        ImGui::GetWindowDrawList()->AddLine(ImGui::GetWindowPos(), {viewport->Pos.x + viewport->Size.x, panelTop},
            FrontendWidgets::ACCENT_COLOR, 2.0f);
        RenderReplayControls();
    }
    else RenderReplayLibrary();
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    FrontendWidgets::PopStyle();
    if (!watching || !m_replayWorld) return;

    auto* overlay = ImGui::GetBackgroundDrawList(viewport);
    if (m_replayPlayer)
    {
        const ImVec2 center{viewport->Pos.x + viewport->Size.x * .5f, viewport->Pos.y + viewport->Size.y * .5f};
        overlay->AddCircle(center, 3, IM_COL32(20, 28, 24, 215), 16, 2);
        overlay->AddCircleFilled(center, 1.3f, IM_COL32_WHITE);
        return;
    }
    // 地図上の選手を直接クリックして視点を切り替えます。密集時はホバーした選手だけ名前を表示します。
    auto& camera = m_renderSystem.GetCamera();
    auto view = camera.GetView(false), projection = camera.GetProj(false);
    DirectX::XMFLOAT4X4 transform;
    DirectX::XMStoreFloat4x4(&transform, DirectX::XMLoadFloat4x4(&view) * DirectX::XMLoadFloat4x4(&projection));
    const auto& io = ImGui::GetIO();
    const bool overWorld = io.MousePos.y < panelTop && !io.WantCaptureMouse;
    float closest = 12 * 12;
    std::uint32_t hovered = 0;
    for (const auto& [id, objectId] : m_replayActors)
    {
        const auto* actor = m_replayWorld->FindObject(objectId);
        if (!actor || !actor->GetComponent<RendererComponent>()->IsEnabled()) continue;
        DirectX::XMFLOAT2 uv;
        if (!ProjectNametagPoint(actor->GetTransform().m_position, transform, uv)) continue;
        const ImVec2 spot{viewport->Pos.x + uv.x * viewport->Size.x, viewport->Pos.y + uv.y * viewport->Size.y};
        if (spot.y >= panelTop) continue;
        overlay->AddCircle(spot, 5, IM_COL32(20, 28, 24, 240), 16, 3);
        overlay->AddCircle(spot, 5, id == m_replayOwner ? IM_COL32(255, 206, 99, 255) : IM_COL32_WHITE, 16, 1.5f);
        const float dx = io.MousePos.x - spot.x, dy = io.MousePos.y - spot.y;
        if (overWorld && dx*dx + dy*dy < closest)
        {
            closest = dx*dx + dy*dy;
            hovered = id;
        }
    }
    if (hovered)
    {
        ImGui::SetTooltip("%s", m_replay->names.at(hovered).c_str());
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_replayPlayer = hovered;
    }
    if (overWorld && ImGui::IsMouseDragging(ImGuiMouseButton_Right))
    {
        const float scale = 1.16f * m_replayHeight / (std::max)(1.0f, viewport->Size.y);
        m_replayCenter.x -= io.MouseDelta.x * scale;
        m_replayCenter.z += io.MouseDelta.y * scale;
    }
}

/** @brief 再生用通信と表示だけを進めます。ライブの入力送信・予測・勝敗処理は実行しません。 */
void ClientRuntime::UpdateReplay(float deltaTime)
{
    if (m_replayDownload)
    {
        const auto state = m_replayDownload->Snapshot();
        if (state.isReplayDownloadFailed || state.phase == LobbyClient::Phase::Failed)
        {
            m_replayStatus = state.isReplayDownloadFailed ? state.replayError : state.message;
            m_replayDownload.reset();
            return;
        }
        if (state.phase == LobbyClient::Phase::Idle && !m_replayRequest.empty())
        {
            if (m_replayDownload->Submit(LobbyClient::Command::ReplayManifest, m_replayRequest))
            {
                m_replayRequest.clear();
                m_replayStatus = "リプレイを取得中…";
            }
        }
        if (!state.isReplayReady)
        {
            if (state.replayTotalBytes) m_replayStatus = std::format("リプレイ取得中   {} / {} KiB",
                state.replayReceivedBytes / 1024, state.replayTotalBytes / 1024);
            return;
        }
        auto replay = std::make_unique<MatchReplay>();
        const bool loaded = MatchReplay::Load(state.replayPath, m_replayMatch, *replay, m_replayStatus);
        m_replayDownload.reset();
        if (!loaded) return;
        OpenReplayWorld(std::move(replay));
        return;
    }
    if (!m_replay) return;
    // 履歴画面は分割ロードし、タイトルは最初に表示するフレームから対戦を描く。
    const bool isTitle = !m_isReplayOpen;
    if (m_isReplayPreparing)
    {
        const auto& map = m_replay->map;
        const auto end = isTitle ? map.m_objects.size() : (std::min)(m_replayMapIndex + 8, map.m_objects.size());
        for (; m_replayMapIndex < end; ++m_replayMapIndex)
        {
            const auto& object = map.m_objects[m_replayMapIndex];
            if (object.m_type != MAP_OBJECT_TYPE::PLAYER_SPAWN &&
                !IsValidObjectId(CreateMapObject(object, true, false, *m_replayWorld)))
            {
                CloseReplay();
                if (isTitle)
                {
                    Logger::Warning("[Title] Could not prepare the replay map. Using the menu background.");
                    m_isTitleReplayUnavailable = true;
                    return;
                }
                m_isReplayOpen = true;
                m_replayStatus = "リプレイの地形を準備できませんでした。";
                return;
            }
        }
        if (end < map.m_objects.size()) return;
        if (!m_preparedPlayerRenderer)
        {
            m_preparedPlayerRenderer = std::make_shared<ModelRendererComponent>();
            LoadPlayerPresentation(*m_preparedPlayerRenderer);
        }
        // 開始配置とマップ要素の範囲から俯瞰の初期位置を決めます。
        Vector3 lo = map.m_objects.front().m_position, hi = lo;
        for (const auto& object : map.m_objects)
        {
            const auto& p = object.m_position;
            const auto& s = object.m_scale;
            lo.x = (std::min)(lo.x, p.x - std::abs(s.x) * .5f);
            lo.z = (std::min)(lo.z, p.z - std::abs(s.z) * .5f);
            hi.x = (std::max)(hi.x, p.x + std::abs(s.x) * .5f);
            hi.z = (std::max)(hi.z, p.z + std::abs(s.z) * .5f);
        }
        m_replayCenter = (lo + hi) * .5f;
        m_replayHeight = std::clamp((std::max)(hi.x-lo.x, hi.z-lo.z), 12.0f, 900.0f);
        m_renderSystem.SetSceneLighting(map.m_lighting);
        m_renderSystem.GetCamera().SetViewMode(CAMERA_VIEW_MODE::FIRST_PERSON);
        m_replayTime = 0;
        m_replaySpeed = 1;
        m_replayPlayer = 0;
        m_isReplayPlaying = true;
        m_isReplayPreparing = false;
        m_replayStatus.clear();
        deltaTime = 0;
    }
    const float step = m_isReplayPlaying ? deltaTime * m_replaySpeed : 0;
    if (isTitle)
    {
        // カットをまたいだ余り時間を持ち越し、最終カットの次も停止せず先頭へ戻す。
        m_titleCutTime += step;
        while (m_titleCutTime >= TITLE_CUTS[m_titleCutIndex].length)
        {
            m_titleCutTime -= TITLE_CUTS[m_titleCutIndex].length;
            m_titleCutIndex = (m_titleCutIndex + 1) % TITLE_CUTS.size();
        }
        const auto& cut = TITLE_CUTS[m_titleCutIndex];
        m_replayTime = cut.start + m_titleCutTime * cut.speed;
    }
    else
    {
        m_replayTime = (std::min)(m_replayTime + step, m_replay->Duration());
        if (m_replayTime >= m_replay->Duration()) m_isReplayPlaying = false;
    }
    for (const auto& [id, object] : m_replayActors)
        m_replayWorld->FindObject(object)->GetComponent<RendererComponent>()->SetEnabled(false);

    // 視点対象がまだ出現していない場合や切断中は俯瞰へ一時的に切り替えます。
    DirectX::XMFLOAT3 eye{m_replayCenter.x, m_replayCenter.y + m_replayHeight, m_replayCenter.z - 0.17633f * m_replayHeight};
    float yaw = 0, pitch = -80;
    m_replayStatus = m_replayPlayer ? "この時刻には選手が接続していません。" : "";
    const auto index = m_replay->FrameAt(m_replayTime);
    const auto& next = m_replay->frames[(std::min)(index + 1, m_replay->frames.size() - 1)];
    const auto& frame = m_replay->frames[index];
    const auto players = m_replay->Sample(m_replayTime);
    for (std::size_t i = 0; i < players.size(); ++i)
    {
        const auto& p = players[i];
        if (!(p.flags & 16)) continue;
        PlayerCrouchAnimation pose{frame.crouchPhases[i]};
        const auto following = std::lower_bound(next.players.begin(), next.players.end(), p.clientId,
            [](const MatchReplay::Player& a, std::uint32_t id) { return a.clientId < id; });
        if (!p.reserved)
            pose.Advance((p.flags & 64) != 0, m_replayTime - frame.tick / 60.0f);
        else if (next.tick > frame.tick && following != next.players.end() && following->clientId == p.clientId &&
            following->objectId == p.objectId && following->spawnEpoch == p.spawnEpoch && following->life == p.life)
            pose.phase = std::lerp(pose.phase, next.crouchPhases[following - next.players.begin()],
                std::clamp((m_replayTime * 60.0f - frame.tick) / (next.tick - frame.tick), 0.0f, 1.0f));
        const float weight = pose.Weight();
        if (p.clientId == m_replayPlayer)
        {
            eye = {p.x, p.y + PlayerPresentation::GetVisualViewOffset(weight), p.z};
            yaw = p.yaw;
            pitch = p.pitch;
            m_replayStatus = std::format("HP {}   弾数 {}   K {} / D {}{}", p.hp, p.ammo, p.kills, p.deaths,
                p.life ? "   脱落 / 復活待ち" : "");
        }
        if (p.clientId == m_replayPlayer || p.life) continue;
        auto found = m_replayActors.find(p.clientId);
        if (found == m_replayActors.end())
        {
            auto* actor = m_replayWorld->CreateObject();
            if (!actor) continue;
            if (m_preparedPlayerRenderer->GetModel())
                actor->AddComponent<ModelRendererComponent>()->ShareLoadedResources(*m_preparedPlayerRenderer);
            else
            {
                actor->AddComponent<PlayerRendererComponent>()->SetColor(0.35f, 0.78f, 1.0f);
                actor->GetTransform().m_scale = PlayerPresentation::SCALE;
            }
            found = m_replayActors.emplace(p.clientId, actor->GetId()).first;
        }
        auto* actor = m_replayWorld->FindObject(found->second);
        actor->GetComponent<RendererComponent>()->SetEnabled(true);
        actor->GetTransform().m_position = {p.x, p.y, p.z};
        actor->GetTransform().m_rotation = Quaternion::CreateFromYawPitchRoll(DirectX::XMConvertToRadians(p.yaw), 0, 0);
        if (auto* renderer = actor->GetComponent<ModelRendererComponent>())
        {
            PosePlayer(*renderer, p, following != next.players.end() && following->clientId == p.clientId ? &*following : nullptr,
                next.tick / 60.0f - m_replayTime, m_replayTime, weight);
            // 対戦シーンと同じアニメーション別の外観設定を適用する。
            if (auto* skin = renderer->Skin())
                ApplyClipAttachment(*renderer, m_replayAnimationStates[actor->GetId()], skin->GetCurrentClipName());
        }
        else if (auto* box = actor->GetComponent<PlayerRendererComponent>()) box->SetCrouchWeight(weight);
    }
    if (isTitle) SetTitleView(TITLE_CUTS[m_titleCutIndex], m_titleCutTime, eye, yaw, pitch);
    auto& camera = m_renderSystem.GetCamera();
    camera.SetTarget(eye);
    camera.Rotate(std::remainder(yaw - camera.GetYawDegrees(), 360.0f), pitch - camera.GetPitchDegrees());
    m_replayWorld->Update(step);
}

/** @brief 画面とカメラの現在値を保存して独立した再生用ワールドを作ります。 */
void ClientRuntime::OpenReplayWorld(std::unique_ptr<MatchReplay> replay)
{
    m_replay = std::move(replay);
    m_beforeReplayCamera = m_renderSystem.GetCamera();
    m_beforeReplayLighting = m_renderSystem.GetSceneLighting();
    m_replayWorld = std::make_unique<GameWorld>();
    m_replayMapIndex = 0;
    m_isReplayPreparing = true;
    m_replayStatus = "試合のマップを読み込み中…";
}

/** @brief 一時停止や逆方向のシークでも同じ時刻に同じ射線とリングを表示します。 */
void ClientRuntime::DrawReplayEffects()
{
    const auto& frame = m_replay->frames[m_replay->FrameAt(m_replayTime)];
    if (frame.ringRadius > 0)
    {
        MatchStatus status;
        status.ringCenterMeters = {frame.ringCenter.x, frame.ringCenter.y, frame.ringCenter.z};
        status.radiusDecimeters = static_cast<std::uint16_t>(std::lround(frame.ringRadius * 10.0f));
        BattleRoyaleMap::DrawWorldBoundary(status);
    }
    const float tick = m_replayTime * 60.0f;
    const auto& shots = m_replay->shots;
    auto shot = std::lower_bound(shots.begin(), shots.end(), tick - 60.0f * ShotTraceEffects::LIFETIME_SECONDS,
        [](const MatchReplay::Shot& s, float t) { return s.tick < t; });
    const auto now = ShotTraceEffects::Clock::now();
    m_shotTraceEffects.Clear();
    for (; shot != shots.end() && shot->tick <= tick; ++shot)
    {
        ShotTraceMessage trace;
        trace.m_shooterClientId = shot->shooter;
        trace.m_origin = {shot->origin[0], shot->origin[1], shot->origin[2]};
        trace.m_endpoint = {shot->endpoint[0], shot->endpoint[1], shot->endpoint[2]};
        const auto age = std::chrono::duration<float>((tick - shot->tick) / 60.0f);
        m_shotTraceEffects.Add(trace, now - std::chrono::duration_cast<ShotTraceEffects::Clock::duration>(age));
    }
    m_shotTraceEffects.Draw(m_renderSystem.GetCamera(), now);
}
