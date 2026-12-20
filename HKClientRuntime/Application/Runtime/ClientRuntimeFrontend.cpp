#include "ClientRuntime.h"
#include "HKClientRuntime/Presentation/UI/Frontend/MatchResultView.h"
#include "HKClientRuntime/Presentation/UI/Hud/HudState.h"
#include "HKGameShared/World/Map/MapCatalog.h"
#include "HKGameShared/World/MatchTuning.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <imgui.h>
#include "02-Debug/Logger.h"
#include "06-World/GameObject.h"
#include "13-Render/Core/DirectX.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "HKClientRuntime/Application/Profile/ClientProfileStore.h"
#include "HKClientRuntime/Application/Settings/ClientOptionsSerializer.h"
#include "HKClientRuntime/Presentation/UI/Frontend/FrontendWidgets.h"
#include "HKClientRuntime/Presentation/Player/Rendering/PlayerRendererComponent.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "12-Network/UserName.h"

// フロント画面・設定・HUDを含む描画と表示オプション。

namespace
{
    // タイトルとポーズの操作を同じ左端・幅で揃え、狭い画面では縦スクロールの余地を残す。
    float BeginMenuActions(const char* _id, const ImGuiViewport& _viewport)
    {
        const float left = _viewport.Pos.x + _viewport.Size.x * 0.08f;
        const float width = (std::min)(std::clamp(_viewport.Size.x * 0.32f, 280.0f, 400.0f), _viewport.Size.x * 0.84f);
        const float top = _viewport.Pos.y + (std::max)(8.0f, (_viewport.Size.y - 286.0f) * 0.5f);
        ImGui::SetCursorScreenPos({left, top});
        ImGui::BeginChild(_id, {width + 20, 0}, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        return width;
    }
}

/** @brief 対戦を背景に名前を編集し、既存のロビー・設定・試合履歴へつなぎます。 */
void ClientRuntime::RenderTitleMenu(const ImGuiViewport& viewport)
{
    using namespace FrontendWidgets;
    const float width = BeginMenuActions("##TitleActions", viewport);
    Heading("プレイヤー名", 30.0f);
    std::array<char, UserNamePolicy::MAX_REQUEST_BYTES + 1> name{};
    std::copy_n(m_userName.data(), (std::min)(m_userName.size(), name.size() - 1), name.data());
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(width);
    ImGui::PushFont(nullptr, 28.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(1, 2, 3, 200));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(202, 211, 203, 160));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    if (ImGui::InputText("##JoinPlayerName", name.data(), name.size(), ImGuiInputTextFlags_AutoSelectAll))
    {
        m_userName = name.data();
        m_frontendStatus.clear();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::PopFont();
    if (!m_frontendStatus.empty()) Caption(m_frontendStatus.c_str(), ERROR_TEXT_COLOR);
    if (TitleMenuButton("ロビーへ", width, BUTTON_KIND::PRIMARY)) OpenLobby();
    if (TitleMenuButton("タイトルに戻る", width, BUTTON_KIND::BACK)) m_isTitleMenuOpen = false;

    const bool hasHistory = m_lobby && m_lobby->IsTcp();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float itemWidth = hasHistory ? (width - 2 * spacing) / 3 : (width - spacing) / 2;
    if (TitleMenuButton("設定", itemWidth, BUTTON_KIND::SECONDARY)) OpenSettings();
    if (hasHistory)
    {
        ImGui::SameLine();
        if (TitleMenuButton("リプレイ", itemWidth, BUTTON_KIND::SECONDARY))
        {
            // 履歴で別の試合を開く前にタイトル用の再生ワールドを解放する。
            CloseReplay();
            m_isReplayOpen = true;
        }
    }
    ImGui::SameLine();
    if (TitleMenuButton("終了", itemWidth, BUTTON_KIND::BACK)) RequestQuit();
    ImGui::EndChild();
}

/**
 * @brief タイトル、ロビー、ゲーム用の全画面ImGuiを描画する関数です。
 * @details 接続先・表示名・接続進行を表示し、名前の検証結果や接続状態に応じて参加・キャンセル・退出操作を受け付けます。
 */
void ClientRuntime::RenderFrontend()
{
    if (m_isReplayOpen)
    {
        RenderReplayPanel();
        return;
    }
    const bool isGameOverlay = m_frontendScene == CLIENT_FRONTEND_SCENE::GAME;
    bool isGameStatusVisible = isGameOverlay;
    if (m_isFrontendPauseMenu)
    {
        isGameStatusVisible = false;
    }
    if (m_isSettingsOpen)
    {
        isGameStatusVisible = false;
    }
    if (isGameStatusVisible)
    {
        if (GetGamePhase() == CLIENT_GAME_PHASE::PLAYING)
        {
            return;
        }
    }

    FrontendWidgets::SetAudio(&m_clientAudio);
    m_frontendTextures.BeginFrame();
    FrontendWidgets::SetTextures(&m_frontendTextures);
    // 設定と一時停止を閉じた後は、現在の試合段階に対応する画面だけを描く。
    if (isGameStatusVisible)
    {
        const bool isResult = GetGamePhase() == CLIENT_GAME_PHASE::RESULTS;
        FrontendWidgets::PushStyle(isResult);
        if (isResult)
        {
            if (MatchResultView::Draw(*this))
            {
                ReturnToLobby();
            }
        }
        else
        {
            RenderGameStatusPanel();
        }
        FrontendWidgets::PopStyle();
        return;
    }

    const bool isLobby = m_frontendScene == CLIENT_FRONTEND_SCENE::LOBBY;
    const bool isTitleTheme = isLobby || m_isSettingsOpen || m_isFrontendPauseMenu;
    FrontendWidgets::PushStyle(isTitleTheme);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float timeSeconds = static_cast<float>(ImGui::GetTime());
    const ImVec2 screenCenter(viewport->Pos.x + viewport->Size.x * 0.5f, viewport->Pos.y + viewport->Size.y * 0.5f);
    ImGui::SetNextWindowPos(viewport->Pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(viewport->Size, ImGuiCond_Always);
    ImGui::SetNextWindowViewport(viewport->ID);
    // デバッグウィンドウを前面へ出せるよう、全画面メニューは最背面に留めます。
    constexpr ImGuiWindowFlags FLAGS = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    const bool isTitle = m_frontendScene == CLIENT_FRONTEND_SCENE::TITLE && !m_isSettingsOpen;
    ImGui::Begin("##ClientFrontend", nullptr, isTitle ? FLAGS | ImGuiWindowFlags_NoBackground : FLAGS);
    ImDrawList& drawList = *ImGui::GetWindowDrawList();
    // ウィンドウのDrawListはWindowPaddingの半分だけ内側で切られるため、背景は画面全体へ広げて描きます。
    drawList.PushClipRect(viewport->Pos, ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y),
                          false);
    if (isGameOverlay)
    {
        if (m_isSettingsOpen)
        {
            FrontendWidgets::DrawDimmer(drawList, viewport->Pos, viewport->Size);
        }
        else
        {
            // タイトルの名前入力と同じ左側の暗幕で、右側に試合の様子を残す。
            FrontendWidgets::DrawTitleOverlay(drawList, *viewport, true);
        }
    }
    else if (isTitleTheme)
    {
        FrontendWidgets::DrawLobbyBackground(drawList, *viewport);
    }
    else if (!isTitle || !m_replayWorld)
    {
        FrontendWidgets::DrawBackground(drawList, viewport->Pos, viewport->Size, timeSeconds);
    }
    if (isTitle) FrontendWidgets::DrawTitleOverlay(drawList, *viewport, m_isTitleMenuOpen);
    drawList.PopClipRect();

    if (m_isRejoining)
    {
        FrontendWidgets::BeginCard("##MatchRejoin", screenCenter, (std::min)(440.0f, viewport->Size.x - 24.0f), true);
        FrontendWidgets::Heading("試合に再接続中", 30.0f);
        FrontendWidgets::AccentRule(72.0f);
        const auto remaining = std::chrono::ceil<std::chrono::seconds>(m_rejoinDeadline - std::chrono::steady_clock::now());
        const auto status = IsMapLoading() || m_isPreparingPlayerAssets ?
            std::string("マップとプレイヤーを準備しています。") :
            std::format("再接続を試みています。残り{}秒", (std::max)(std::int64_t{0}, remaining.count()));
        FrontendWidgets::Caption(status.c_str());
        if (FrontendWidgets::TitleMenuButton("中止してロビーへ", ImGui::GetContentRegionAvail().x, FrontendWidgets::BUTTON_KIND::BACK))
        {
            ReturnToLobby();
        }
        FrontendWidgets::EndCard();
    }
    else if (m_isSettingsOpen)
    {
        RenderSettingsPanel(screenCenter);
    }
    else if (m_frontendScene == CLIENT_FRONTEND_SCENE::TITLE)
    {
        if (m_isTitleMenuOpen) RenderTitleMenu(*viewport);
        else if (FrontendWidgets::TitleStartButton(*viewport)) m_isTitleMenuOpen = true;
    }
    else
    {
        bool isTcpLobbyScene = false;
        // 各条件を元の順序で確認し、成立した場合だけ後続の本処理へ進む。
        if (m_frontendScene == CLIENT_FRONTEND_SCENE::LOBBY)
        {
            if (m_lobby)
            {
                if (m_lobby->IsTcp())
                {
                    isTcpLobbyScene = true;
                }
            }
        }
        if (isTcpLobbyScene)
        {
            const bool isConnectingBattle =
                m_connection && m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTING;
            const auto result = lobbyView.Draw(m_lobbyState, m_frontendStatus, m_lobbyCommandPending != 0,
                                               isConnectingBattle, m_isPreparingPlayerAssets || IsMapLoading());

            // Viewには通信やシーンの所有権を渡さず、返された操作をRuntime側で解釈する。
            switch (result.action)
            {
            case LobbyView::ACTION::SETTINGS:
                OpenSettings();
                break;
            case LobbyView::ACTION::BACK:
                ReturnToTitle();
                break;

            case LobbyView::ACTION::READY:
                m_selectedMatchMode = result.matchMode;
                JoinServer();
                break;
            case LobbyView::ACTION::RECONNECT:
                // JoinServerが接続状態を見て、Readyと再接続のどちらが必要かを判断する。
                JoinServer();
                break;

            case LobbyView::ACTION::CANCEL:
                CancelLobbyMatch();
                break;

            default:
                // 操作がないフレームでは、描画だけで通信状態を変えない。
                break;
            }

            if (!result.chat.empty())
            {
                // 表示履歴はサーバー配信で更新するため、送信時点ではここに追加しない。
                const auto chatRequest = m_lobby->Submit(LobbyClient::Command::Chat, result.chat);
                if (chatRequest != 0)
                {
                    // 通信キューに受理された本文だけ消し、保存応答はLobbyClientに任せる。
                    lobbyView.ConfirmChatSubmitted();
                }
                else
                {
                    // 応答待ちや切断で未受付なら入力を残し、送信したように見せない。
                    m_frontendStatus = "Chat was not accepted. Wait for the pending send or reconnect.";
                }
            }
        }
        else if (m_frontendScene == CLIENT_FRONTEND_SCENE::LOBBY)
        {
            FrontendWidgets::BeginCard("##LobbyCard", screenCenter, (std::min)(540.0f, viewport->Size.x - 24.0f), true);
            const float contentWidth = ImGui::GetContentRegionAvail().x;
            FrontendWidgets::Heading("LOBBY", 40.0f);
            ImGui::SameLine();
            if (FrontendWidgets::TitleMenuButton("設定", 100.0f))
            {
                OpenSettings();
            }
            FrontendWidgets::AccentRule(80.0f);

            const auto infoRow = [](const char* _label, const std::string& _value)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, FrontendWidgets::MUTED_TEXT_COLOR);
                ImGui::TextUnformatted(_label);
                ImGui::PopStyleColor();
                ImGui::SameLine(130.0f);
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(_value.c_str());
                ImGui::PopTextWrapPos();
            };
            if (!m_lobby)
            {
                ImGui::TextUnformatted("CONNECTION");
                const ClientConnectionProfile* selectedProfile =
                    m_connectionProfiles.Find(m_connectionProfiles.m_selectedProfile);
                const char* connectionLabel = "Choose a connection";
                if (selectedProfile != nullptr)
                {
                    connectionLabel = selectedProfile->GetLabel();
                }
                ImGui::BeginDisabled(!CanChangeConnectionProfile());
                ImGui::SetNextItemWidth(contentWidth);
                if (ImGui::BeginCombo("##ConnectionProfile", connectionLabel))
                {
                    for (const ClientConnectionProfile& profile : m_connectionProfiles.m_entries)
                    {
                        ImGui::BeginDisabled(!profile.m_isConfigured);
                        if (ImGui::Selectable(profile.GetLabel(),
                                              profile.m_id == m_connectionProfiles.m_selectedProfile))
                        {
                            SelectConnectionProfile(profile.m_id);
                        }
                        ImGui::EndDisabled();
                    }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                FrontendWidgets::Caption("1 Server / 2 Same PC / 3 LAN. Start the server separately.");
            }
            else
            {
                FrontendWidgets::Caption("Ready to join matchmaking. The lobby assigns your game server.");
            }
            infoRow("SERVER", m_frontendEndpointLabel);
            if (m_lobby)
            {
                const char* status = "Not connected";
                switch (m_lobbyState.phase)
                {
                case LobbyClient::Phase::Connecting:
                    status = "Connecting to lobby";
                    break;
                case LobbyClient::Phase::Idle:
                    status = "Idle";
                    break;
                case LobbyClient::Phase::Queued:
                    status = "Matching";
                    break;
                case LobbyClient::Phase::Preparing:
                    status = "Preparing server";
                    break;
                case LobbyClient::Phase::Assigned:
                    status = "Server assigned";
                    break;
                case LobbyClient::Phase::Playing:
                    status = "Match in progress";
                    break;
                case LobbyClient::Phase::Result:
                    status = "Match complete";
                    break;
                case LobbyClient::Phase::Failed:
                    status = "Unavailable";
                    break;
                default:
                    break;
                }
                infoRow("LOBBY", status);
                if (!m_lobbyResult.empty())
                {
                    ImGui::TextWrapped("%s", m_lobbyResult.c_str());
                }
            }
            const bool hasSavedProfile = m_profile || m_historyProfile;
            infoRow("PROFILE", hasSavedProfile ? "Saved profile" : "Guest (name is not saved)");
            ImGui::Dummy(ImVec2(0.0f, 6.0f));

            const bool isConnecting =
                m_connection.has_value() && m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTING;
            ImGui::Text("LOADED MAP: %s", MapCatalog::Label(m_mapFilePath));
            ImGui::BeginDisabled(!CanChangeMap() || (m_lobby && m_lobbyState.phase != LobbyClient::Phase::Idle));
            ImGui::SetNextItemWidth(contentWidth);
            const char* mapLabel = nullptr;
            if (IsMapLoading())
            {
                mapLabel = MapCatalog::Label(m_pendingMapPath);
            }
            else
            {
                mapLabel = MapCatalog::Label(m_mapFilePath);
            }
            if (ImGui::BeginCombo("##LobbyMap", mapLabel))
            {
                for (const auto& entry : MapCatalog::Entries)
                {
                    if (ImGui::Selectable(entry.m_name, m_mapFilePath == entry.m_path))
                    {
                        RequestMapChange(entry.m_path);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            FrontendWidgets::Caption("On join, the installed server map is selected automatically.");
            if (!m_mapStatus.empty())
            {
                FrontendWidgets::Caption(m_mapStatus.c_str());
            }
            if (IsMapLoading())
            {
                ImGui::ProgressBar(static_cast<float>(m_mapLoadIndex) /
                                       static_cast<float>(m_pendingMap->m_objects.size()),
                                   ImVec2(-1, 0));
                if (FrontendWidgets::TitleMenuButton("CANCEL MAP LOAD", contentWidth, FrontendWidgets::BUTTON_KIND::BACK))
                {
                    CancelMapChange();
                }
            }
            ImGui::TextUnformatted("PLAYER NAME");
            std::array<char, UserNamePolicy::MAX_REQUEST_BYTES + 1> userNameBuffer{};
            const std::size_t userNameLength = (std::min)(m_userName.size(), UserNamePolicy::MAX_REQUEST_BYTES);
            std::copy_n(m_userName.data(), userNameLength, userNameBuffer.data());
            ImGui::BeginDisabled(isConnecting || m_isPreparingPlayerAssets);
            ImGui::SetNextItemWidth(contentWidth);
            if (ImGui::InputText("##UserName", userNameBuffer.data(), userNameBuffer.size()))
            {
                m_userName = userNameBuffer.data();
                if (!m_hasProfileFailure)
                {
                    m_frontendStatus.clear();
                }
            }
            ImGui::EndDisabled();
            const std::string nameHint = std::format("UTF-8, up to {} bytes.", UserNamePolicy::MAX_REQUEST_BYTES);
            FrontendWidgets::Caption(nameHint.c_str());
            if (!m_frontendStatus.empty())
            {
                FrontendWidgets::Caption(m_frontendStatus.c_str(), FrontendWidgets::ERROR_TEXT_COLOR);
            }
            ImGui::Dummy(ImVec2(0.0f, 4.0f));

            {
                bool isLobbyOperationPending = false;
                // 各条件を元の順序で確認し、成立した場合だけ後続の本処理へ進む。
                if (m_lobby)
                {
                    if (m_lobbyCommandPending)
                    {
                        isLobbyOperationPending = true;
                    }
                    else
                    {
                        if (m_lobbyState.phase == LobbyClient::Phase::Queued)
                        {
                            isLobbyOperationPending = true;
                        }
                        else
                        {
                            if (m_lobbyState.phase == LobbyClient::Phase::Preparing)
                            {
                                isLobbyOperationPending = true;
                            }
                        }
                    }
                }
                if (isLobbyOperationPending)
                {
                    FrontendWidgets::Spinner(11.0f, timeSeconds);
                    ImGui::SameLine();
                    ImGui::TextUnformatted("Waiting for lobby...");
                    ImGui::BeginDisabled(m_lobbyCommandPending);
                    if (FrontendWidgets::TitleMenuButton("CANCEL MATCHING", contentWidth, FrontendWidgets::BUTTON_KIND::BACK))
                    {
                        CancelLobbyMatch();
                    }
                    ImGui::EndDisabled();
                }
                else if (m_isPreparingPlayerAssets)
                {
                    FrontendWidgets::Spinner(11.0f, timeSeconds);
                    ImGui::SameLine();
                    ImGui::TextUnformatted("Loading player assets...");
                    if (FrontendWidgets::TitleMenuButton("CANCEL", contentWidth, FrontendWidgets::BUTTON_KIND::BACK))
                    {
                        CancelLobbyMatch();
                    }
                }
                else if (isConnecting)
                {
                    FrontendWidgets::Spinner(11.0f, timeSeconds);
                    ImGui::SameLine();
                    const int dotCount = static_cast<int>(timeSeconds * 3.0f) % 4;
                    const std::string connectingText =
                        "Connecting" + std::string(static_cast<std::size_t>(dotCount), '.');
                    ImGui::TextUnformatted(connectingText.c_str());
                    if (FrontendWidgets::TitleMenuButton("CANCEL", contentWidth, FrontendWidgets::BUTTON_KIND::BACK))
                    {
                        CancelLobbyMatch();
                    }
                }
                else
                {
                    const bool isUserNameValid =
                        UserNamePolicy::ValidateRequestedName(UserNamePolicy::NormalizeRequestedName(m_userName));
                    ImGui::BeginDisabled(!isUserNameValid || m_hasProfileFailure || IsMapLoading());
                    const char* joinLabel = "MATCHING";
                    if (!m_lobby)
                    {
                        joinLabel = "JOIN SERVER";
                    }
                    else if (m_lobbyState.phase == LobbyClient::Phase::Failed)
                    {
                        joinLabel = "RECONNECT LOBBY";
                    }
                    else if (m_lobbyState.phase == LobbyClient::Phase::Closed)
                    {
                        joinLabel = "RECONNECT LOBBY";
                    }
                    else if (!m_lobbyAssignment.matchId.empty())
                    {
                        joinLabel = "REJOIN MATCH";
                    }
                    if (FrontendWidgets::TitleMenuButton(joinLabel, contentWidth, FrontendWidgets::BUTTON_KIND::PRIMARY))
                    {
                        JoinServer();
                    }
                    ImGui::EndDisabled();
                    if (m_lobby)
                    {
                        if (!m_lobbyAssignment.matchId.empty())
                        {
                            if (FrontendWidgets::TitleMenuButton("LEAVE MATCH", contentWidth,
                                                        FrontendWidgets::BUTTON_KIND::BACK))
                            {
                                CancelLobbyMatch();
                            }
                        }
                    }
                    if (m_lobby)
                    {
                        if (!m_lobbyAssignment.matchId.empty())
                        {
                            if (m_lobbyState.phase == LobbyClient::Phase::Idle)
                            {
                                if (FrontendWidgets::TitleMenuButton("FIND NEW MATCH", contentWidth))
                                {
                                    m_lobbyAssignment = {};
                                    JoinServer();
                                }
                            }
                        }
                    }
                    if (!isUserNameValid)
                    {
                        FrontendWidgets::Caption("Enter a valid user name to join.", FrontendWidgets::ERROR_TEXT_COLOR);
                    }
                    if (FrontendWidgets::TitleMenuButton("BACK", contentWidth, FrontendWidgets::BUTTON_KIND::BACK))
                    {
                        ReturnToTitle();
                    }
                }
            }
            FrontendWidgets::EndCard();
        }
        else
        {
            RenderPauseMenu(*viewport);
        }
    }

    ImGui::End();
    FrontendWidgets::PopStyle();
}

void ClientRuntime::RenderPauseMenu(const ImGuiViewport& _viewport)
{
    using namespace FrontendWidgets;
    const float width = BeginMenuActions("##PauseActions", _viewport);
    const float logoWidth = (std::min)(215.0f, width * 0.62f);
    const auto origin = ImGui::GetCursorScreenPos();
    DrawLogo(*ImGui::GetWindowDrawList(), origin, logoWidth);
    ImGui::SetCursorPosX(logoWidth + 16.0f);
    Heading("メニュー", 28.0f);

    // Escでメニューを開いてもオンラインの試合は進む。実際の停止状態と残り時間を伝える。
    std::string status;
    if (m_isMatchEnded)
    {
        status = "試合終了";
    }
    else if (!m_isMatchStarted)
    {
        status = "開始待ち";
    }
    else
    {
        status = m_isMatchPaused ? "試合停止中" : "試合進行中";
        status += "   " + FormatHudClock(GetMatchRemainingMilliseconds());
    }

    ImGui::SetCursorPosY(46.0f);
    Heading(status.c_str(), 21.0f, TITLE_GOLD);

    // UTF-8の文字の境界で省略し、長い名前でも試合情報と操作欄を押し出さない。
    const float nameWidth = width - (ImGui::GetItemRectMax().x - origin.x) - 14.0f;
    const float suffixWidth = ImGui::CalcTextSize("...").x;
    if (nameWidth > suffixWidth)
    {
        std::string playerName = m_userName;
        if (m_connection.has_value())
        {
            if (m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED)
            {
                playerName = m_connection->GetPlayerName();
            }
        }
        if (ImGui::CalcTextSize(playerName.c_str()).x > nameWidth)
        {
            const char* end = nullptr;
            ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), nameWidth - suffixWidth,
                0.0f, playerName.c_str(), nullptr, &end);
            playerName.resize(end - playerName.c_str());
            playerName += "...";
        }
        ImGui::SameLine(width - ImGui::CalcTextSize(playerName.c_str()).x);
        ImGui::TextUnformatted(playerName.c_str());
    }

    ImGui::SetCursorPosY(86.0f);
    if (TitleMenuButton("ゲームに戻る", width, BUTTON_KIND::PRIMARY))
    {
        m_isFrontendPauseMenu = false;
        bool isMenuInput = GetGamePhase() != CLIENT_GAME_PHASE::PLAYING;
        if (m_isMatchPaused)
        {
            isMenuInput = true;
        }
        SetMenuInputActive(isMenuInput);
    }
    if (TitleMenuButton("設定", width))
    {
        OpenSettings();
    }
    if (TitleMenuButton("ロビーに戻る", width, BUTTON_KIND::BACK))
    {
        ReturnToLobby();
    }
    ImGui::Dummy({0, 2});
    Caption("Esc   メニューを閉じる      F3   通信情報", TITLE_MUTED);
    ImGui::EndChild();
}

/** @brief 開始前のカウントダウンと退出操作を画面下へ表示します。 */
void ClientRuntime::RenderGameStatusPanel()
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    constexpr float PANEL_WIDTH = 440.0f;
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f, viewport->Pos.y + viewport->Size.y - 36.0f),
        ImGuiCond_Always,
        ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowSize(ImVec2(PANEL_WIDTH, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(14, 18, 28, 225));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
    constexpr ImGuiWindowFlags FLAGS = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
    ImGui::Begin("##ClientGameStatus", nullptr, FLAGS);
    const float contentWidth = PANEL_WIDTH - 48.0f;
    FrontendWidgets::Spinner(10.0f, static_cast<float>(ImGui::GetTime()));
    ImGui::SameLine(0.0f, 14.0f);
    const bool isStartCountdown = MatchTuning::IsStartCountdown(
        IsMatchStarted(), IsMatchEnded(), m_matchRemainingMilliseconds);
    std::string heading = "WAITING FOR MATCH";
    if (isStartCountdown)
    {
        heading = std::format("MATCH STARTS IN {}", (m_matchRemainingMilliseconds + 999U) / 1000U);
    }
    FrontendWidgets::Heading(heading.c_str(), 26.0f);
    FrontendWidgets::AccentRule(60.0f);
    if (m_connection.has_value())
    {
        if (m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED)
        {
            const std::string playingAs = "Playing as " + m_connection->GetPlayerName();
            FrontendWidgets::Caption(playingAs.c_str());
        }
    }
    if (isStartCountdown)
    {
        FrontendWidgets::Caption("Get ready. The match will start automatically.");
    }
    else
    {
        FrontendWidgets::Caption("Waiting for the server to start the match.");
    }
    if (FrontendWidgets::Button("LEAVE", contentWidth, FrontendWidgets::BUTTON_KIND::BACK))
    {
        ReturnToLobby();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

namespace
{
    // 各グループを上から順に読み、キー設定の保存順は変更しない。
    struct KeyGroup
    {
        const char* heading;
        ClientKeys::Action first;
        ClientKeys::Action end;
    };

    constexpr KeyGroup KEY_GROUPS[] = {
        {"移動", ClientKeys::Forward, ClientKeys::Fire},
        {"戦闘", ClientKeys::Fire, ClientKeys::Scoreboard},
        {"スコア・マップ", ClientKeys::Scoreboard, ClientKeys::ForwardAlt},
        {"移動の予備キー", ClientKeys::ForwardAlt, ClientKeys::Count},
    };

    void SettingsHeading(const char* _text)
    {
        const auto pos = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddQuadFilled({pos.x + 4, pos.y + 3}, {pos.x + 9, pos.y + 3},
            {pos.x + 5, pos.y + 22}, {pos.x, pos.y + 22}, FrontendWidgets::TITLE_GOLD);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16);
        FrontendWidgets::Heading(_text, 24.0f, FrontendWidgets::TITLE_GOLD);
    }
}

void ClientRuntime::RenderKeyBindings()
{
    using namespace FrontendWidgets;
    const float width = ImGui::GetContentRegionAvail().x;
    const bool isTwoColumns = width >= 510.0f;
    constexpr float GAP = 26.0f;
    const float cellWidth = isTwoColumns ? (width - GAP) * 0.5f : width;
    // 長い方の列に見出し2件とボタン10件。高さが足りない場合だけ一覧がスクロールする。
    const float availableHeight = ImGui::GetContentRegionAvail().y;
    const float spacing = availableHeight < 380.0f ? 3.0f : 5.0f;
    const float rowHeight = std::clamp(std::floor((availableHeight - 2 * 24 - 11 * spacing) / 10), 22.0f, 29.0f);
    const auto origin = ImGui::GetCursorPos();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8, spacing});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {6, (rowHeight - ImGui::GetFontSize()) * 0.5f});
    ImGui::BeginGroup();
    for (const auto& group : KEY_GROUPS)
    {
        if (isTwoColumns)
        {
            if (group.first == ClientKeys::Scoreboard)
            {
                ImGui::EndGroup();
                ImGui::SetCursorPos({origin.x + cellWidth + GAP, origin.y});
                ImGui::BeginGroup();
            }
        }
        SettingsHeading(group.heading);
        for (int index = group.first; index < group.end; ++index)
        {
            ImGui::PushID(index);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(ClientKeys::bindings[index].label);
            constexpr float KEY_WIDTH = 110.0f;
            // SameLineの基準は現在のグループの左端。右列の開始位置を重ねて加算しない。
            ImGui::SameLine(cellWidth - KEY_WIDTH);
            const bool isListening = index == m_keyCapture;
            const auto name = isListening ? "入力待ち" : ClientKeys::Label(m_options.m_bindings.keys[index]);
            if (SettingsButton(name.c_str(), {KEY_WIDTH, rowHeight}, isListening))
            {
                m_keyCapture = static_cast<ClientKeys::Action>(index);
                m_bindingNotice.clear();
            }
            ImGui::PopID();
        }
    }
    ImGui::EndGroup();
    ImGui::PopStyleVar(2);
}

// タブ・説明・保存操作の位置は固定し、低い画面で一覧だけをスクロールする。
void ClientRuntime::RenderSettingsPanel(ImVec2 _screenCenter)
{
    using namespace FrontendWidgets;
    const auto size = ImGui::GetMainViewport()->Size;
    const float width = (std::min)(772.0f, size.x - 24.0f);
    const float height = (std::min)(528.0f, size.y - 24.0f);
    const float left = _screenCenter.x - width * 0.5f;
    const float top = _screenCenter.y - height * 0.5f;
    const bool isCapturing = m_keyCapture != ClientKeys::Count;
    const bool isNarrow = width < 510.0f;
    constexpr float HEADER_HEIGHT = 48.0f;
    constexpr float FOOTER_HEIGHT = 50.0f;
    const float padding = height < 470.0f ? 12.0f : 18.0f;

    if (!isNarrow)
    {
        DrawLogo(*ImGui::GetWindowDrawList(), {left, top + 5}, 170.0f);
        ImGui::SetCursorScreenPos({left + 185, top + 4});
        Heading("設定", 24.0f);
    }
    const float tabWidth = (std::min)(132.0f, (width - 8.0f) * 0.5f);
    ImGui::SetCursorScreenPos({left + width - tabWidth * 2 - 8, top});
    ImGui::BeginDisabled(isCapturing);
    if (SettingsButton("音量・感度", {tabWidth, 34}, !m_isKeyTab))
    {
        m_isKeyTab = false;
    }
    ImGui::SameLine(0, 8);
    if (SettingsButton("キー配置", {tabWidth, 34}, m_isKeyTab))
    {
        m_isKeyTab = true;
    }
    ImGui::EndDisabled();

    ImGui::SetCursorScreenPos({left, top + HEADER_HEIGHT});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {padding, padding});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8, 6});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, TITLE_PANEL);
    ImGui::BeginChild("##SettingsPanel", {width, height - HEADER_HEIGHT},
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleColor();

    std::string hint = "Ctrl ＋ クリックで数値を直接入力できます。";
    if (m_isKeyTab)
    {
        hint = "変更するキーを選択してください。使用中のキーは入れ替わります。";
        if (isCapturing)
        {
            hint = std::format("「{}」に割り当てるキーを押してください（Escで取消）",
                ClientKeys::bindings[m_keyCapture].label);
        }
        if (!m_bindingNotice.empty())
        {
            hint = m_bindingNotice;
        }
    }
    Caption(hint.c_str(), isCapturing ? TITLE_GOLD : TITLE_MUTED);
    ImGui::Separator();
    ImGui::BeginChild(m_isKeyTab ? "##Bindings" : "##Audio", {0, -FOOTER_HEIGHT});
    ImGui::BeginDisabled(isCapturing);
    if (m_isKeyTab)
    {
        RenderKeyBindings();
    }
    else
    {
        RenderAudioControls(ImGui::GetContentRegionAvail().x);
    }
    ImGui::EndDisabled();
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::BeginDisabled(isCapturing);
    const float halfWidth = (ImGui::GetContentRegionAvail().x - 8.0f) * 0.5f;
    if (TitleMenuButton("初期値に戻す", (std::min)(154.0f, halfWidth)))
    {
        // リセット対象は開いているタブに限定し、もう一方の編集中の値を残す。
        if (m_isKeyTab)
        {
            m_options.m_bindings = ClientKeys{};
            m_bindingNotice.clear();
        }
        else
        {
            const auto keys = m_options.m_bindings;
            m_options = ClientOptions{};
            m_options.m_bindings = keys;
            ApplyClientOptions();
        }
    }
    const float saveWidth = (std::min)(200.0f, halfWidth);
    ImGui::SameLine(width - padding - saveWidth);
    if (TitleMenuButton("保存して戻る", saveWidth, BUTTON_KIND::PRIMARY, 36.0f))
    {
        CloseSettings();
    }
    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);

    // 選択したフレームのクリックは登録せず、次の入力だけを受け取ります。
    if (!isCapturing)
    {
        return;
    }
    const auto& keyboard = m_windowSystem.GetKeyboard();
    for (int key = 1; key < KeyboardInput::KEY_COUNT; ++key)
    {
        if (!keyboard.IsPressed(key))
        {
            continue;
        }
        const auto& keys = m_options.m_bindings.keys;
        const auto used = std::find(keys.begin(), keys.end(), key);
        if (!m_options.m_bindings.Assign(m_keyCapture, key))
        {
            m_bindingNotice = "そのキーは使えません。別のキーを押してください（Escで取消）";
            continue;
        }
        m_bindingNotice.clear();
        if (used != keys.end())
        {
            const auto other = used - keys.begin();
            if (other != m_keyCapture)
            {
                m_bindingNotice = std::format("「{}」と「{}」のキーを入れ替えました。",
                    ClientKeys::bindings[m_keyCapture].label, ClientKeys::bindings[other].label);
            }
        }
        m_keyCapture = ClientKeys::Count;
        m_clientAudio.PlayUi(GAME_SOUND::UI_CLICK);
        break;
    }
}

// 音量とマウス感度を描画します。_width はスクロールバーを除いた表示幅です。
void ClientRuntime::RenderAudioControls(float _width)
{
    const float spacing = std::clamp((ImGui::GetContentRegionAvail().y - 232.0f) / 11.0f, 1.0f, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8, spacing});
    SettingsHeading("音量");
    // 操作が確定したら音量を適用し、対応する音を一度だけ試聴する。
    if (FrontendWidgets::PercentSlider("全体", &m_options.m_masterVolume, _width))
    {
        ApplyClientOptions();
        m_clientAudio.PlayUi(GAME_SOUND::UI_CLICK);
    }
    if (FrontendWidgets::PercentSlider("効果音", &m_options.m_effectsVolume, _width))
    {
        ApplyClientOptions();
        m_clientAudio.Play(GAME_SOUND::FIRE, 0.9f);
    }
    if (FrontendWidgets::PercentSlider("操作音", &m_options.m_interfaceVolume, _width))
    {
        ApplyClientOptions();
        m_clientAudio.PlayUi(GAME_SOUND::UI_CLICK);
    }
    if (!m_clientAudio.IsAvailable())
    {
        FrontendWidgets::Caption("音声の出力先が見つかりません。", FrontendWidgets::ERROR_TEXT_COLOR);
    }

    if (spacing > 4.0f)
    {
        ImGui::Dummy({0.0f, 4.0f});
    }
    SettingsHeading("操作");
    if (FrontendWidgets::ScaleSlider(
        "マウス感度",
        &m_options.m_mouseSensitivity,
        ClientOptions::MIN_MOUSE_SENSITIVITY,
        ClientOptions::MAX_MOUSE_SENSITIVITY,
        _width))
    {
        ApplyClientOptions();
    }
    ImGui::PopStyleVar();
}

/**
 * @brief 設定画面を開く関数です。
 */
void ClientRuntime::OpenSettings()
{
    // 先に別のウィンドウで保存した設定を反映します。
    if (ClientOptionsSerializer::Load(std::string(ClientOptionsSerializer::DEFAULT_PATH), m_options))
        ApplyClientOptions();
    m_optionsBeforeEdit = m_options;
    m_isKeyTab = false;
    m_bindingNotice.clear();
    m_isSettingsOpen = true;
}

/**
 * @brief 設定画面を閉じて個人設定を保存する関数です。
 */
void ClientRuntime::CloseSettings()
{
    m_keyCapture = ClientKeys::Count;
    m_isSettingsOpen = false;
    if (m_options != m_optionsBeforeEdit) SaveClientOptions();
}

/**
 * @brief 個人設定を範囲へ丸めてファイルへ保存する関数です。
 */
void ClientRuntime::SaveClientOptions()
{
    ApplyClientOptions();
    if (!ClientOptionsSerializer::Save(std::string(ClientOptionsSerializer::DEFAULT_PATH), m_options))
    {
        Logger::Warning("[ClientRuntime] Could not save client options.");
    }
}

/**
 * @brief 個人設定を範囲へ丸めて音量へ反映する関数です。
 */
void ClientRuntime::ApplyClientOptions()
{
    m_options = ClampClientOptions(m_options);
    m_clientAudio.ApplyVolumes(AudioVolumeSettings{
        m_options.m_masterVolume,
        m_options.m_effectsVolume,
        m_options.m_interfaceVolume });
}

// 生存中の自分から見たチーム表示を、通常のワールド描画と近距離の遮蔽パスへ反映します。
void ClientRuntime::DrawMatchWorld()
{
    const GameObject* local = m_world.FindObject(m_localPlayerObjectId);
    const bool stylePlayers = local && m_connection && !m_isLocalPlayerDead && m_matchStatus.mode != 0 &&
        GetGamePhase() == CLIENT_GAME_PHASE::PLAYING && GetInputMode() == CLIENT_INPUT_MODE::GAMEPLAY &&
        !IsMatchPaused() && !IsMatchEnded();
    auto& camera = m_renderSystem.GetCamera();
    const auto eye = camera.GetPos();
    const auto look = camera.GetLook();
    WallOcclusion::View view{eye, {}, camera.GetNearPlane(), camera.GetFarPlane()};
    DirectX::XMStoreFloat3(&view.forward, DirectX::XMVector3Normalize(DirectX::XMVectorSubtract(
        DirectX::XMLoadFloat3(&look), DirectX::XMLoadFloat3(&eye))));

    constexpr float GHOST_DISTANCE = 12.0f;
    constexpr float FADE_DISTANCE = 4.0f;
    const auto origin = local ? local->GetRenderTransform().m_position : Vector3{};
    // 最大4対4。ロスターに登録された味方だけを、地形深度が揃った後で描きます。
    std::array<const ModelRendererComponent*, 4> ghosts{};
    size_t ghostCount = 0;
    std::vector<const ModelRendererComponent*> enemies;
    m_renderSystem.DrawWorld(m_world, [&](const GameObject& object, const RendererComponent& renderer)
    {
        const auto* state = GetPlayerState(object);
        if (object.GetId() == m_localPlayerObjectId ||
            (state && m_connection && state->m_clientIdValue == m_connection->GetClientId())) return false;
        const auto relation = state ? m_matchStatus.GetRelation(state->m_clientIdValue) : MatchStatus::Relation::Unknown;
        // 通常パスと敵の輪郭から同時に除外します。味方の壁越し表示とライト視点の影は維持します。
        const auto* model = dynamic_cast<const ModelRendererComponent*>(&renderer);
        if (!state || relation == MatchStatus::Relation::Enemy)
        {
            // 実際のモデル境界内の点が見えていれば、装備と全ボーンの境界計算を省けます。
            DirectX::XMFLOAT3 probe;
            DirectX::BoundingBox bounds;
            if ((!model || !model->TryGetDrawBoundsProbe(probe) || m_wallOcclusion.HasWallBefore(view, probe)) &&
                renderer.TryGetWorldDrawBounds(bounds) && m_wallOcclusion.Hides(view, bounds)) return true;
        }
        if (!stylePlayers || !state || state->m_lifeState != PLAYER_LIFE_STATE::ALIVE) return false;
        if (!model || relation == MatchStatus::Relation::Unknown) return false;

        ModelShader::SurfaceStyle style;
        if (relation == MatchStatus::Relation::Enemy)
        {
            enemies.push_back(model);
            return false;
        }
        else
        {
            auto center = object.GetRenderTransform().m_position;
            center.y += PlayerBody::HalfHeightAtStep(GetPlayerMotionState(object).m_crouchStep) - PlayerBody::GetHalfHeight();
            const float distance = (center - origin).Length();
            if (distance >= GHOST_DISTANCE) return false;
            style.coverage = std::clamp(0.30f + 0.70f * distance / FADE_DISTANCE, 0.30f, 1.0f);
            if (ghostCount < ghosts.size() && GetNametagOcclusion().IsOccluded(eye, center))
                ghosts[ghostCount++] = model;
        }
        model->DrawWithStyle(style);
        return true;
    });

    m_renderSystem.DrawModelOutlines(enemies);
    if (ghostCount == 0) return;
    ModelShader::SurfaceStyle silhouette;
    silhouette.accent = {0.30f, 0.73f, 1.0f, 0.0f};
    silhouette.coverage = 0.32f;
    silhouette.solid = 1.0f;
    SetDepthTest(DEPTH_OCCLUDED_READ_ONLY);
    for (size_t i = 0; i < ghostCount; ++i) ghosts[i]->DrawWithStyle(silhouette);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
}

/**
 * @brief 現在のクライアント画面と3Dワールドを描画する関数です。
 */
void ClientRuntime::Render()
{
    if (!m_renderSystem.IsInitialized())
    {
        return;
    }
    if (!m_renderSystem.BeginFrame(
            m_windowSystem.GetClientWidth(),
            m_windowSystem.GetClientHeight()))
    {
        return;
    }

    const bool isFrontendOverlay = m_isFrontendEnabled
        && m_frontendScene != CLIENT_FRONTEND_SCENE::GAME;
    if (m_replayWorld && !m_isReplayPreparing && !m_isSettingsOpen)
    {
        m_renderSystem.RenderShadowDepth(*m_replayWorld);
        m_renderSystem.DrawWorld(*m_replayWorld);
        DrawReplayEffects();
    }
    if (!isFrontendOverlay && m_isWorldGridVisible)
    {
        m_renderSystem.DrawGrid();
    }
    if (!isFrontendOverlay)
    {
        m_renderSystem.RenderShadowDepth(m_world);
        DrawMatchWorld();
        if (m_matchStatus.mode == 5 && IsMatchStarted() && !IsMatchEnded())
            BattleRoyaleMap::DrawWorldBoundary(m_matchStatus);
        // 射線があるフレームだけ発射者を集め、連射時に射線ごとにワールドを走査しない。
        std::unordered_map<std::uint32_t, GameObject*> players;
        bool isPlayerLookupReady = false;
        const auto resolveMuzzle = [this, &players, &isPlayerLookupReady](std::uint32_t _clientId, Vector3& _muzzle)
        {
            // 自分の予測表示は今回の対象外。サーバーの発射点をそのまま使う。
            if (m_connection.has_value())
            {
                if (_clientId == m_connection->GetClientId())
                {
                    return false;
                }
            }
            if (!isPlayerLookupReady)
            {
                m_world.ForEachObject([&players](GameObject& _object)
                {
                    const PlayerState* playerState = GetPlayerState(_object);
                    if (playerState == nullptr)
                    {
                        return;
                    }
                    players.emplace(playerState->m_clientIdValue, &_object);
                });
                isPlayerLookupReady = true;
            }
            const auto found = players.find(_clientId);
            if (found == players.end())
            {
                return false;
            }
            GameObject* player = found->second;
            ModelRendererComponent* renderer = player->GetComponent<ModelRendererComponent>();
            if (renderer != nullptr)
            {
                if (renderer->GetModel() == nullptr)
                {
                    renderer = nullptr;
                }
            }
            if (renderer != nullptr)
            {
                const auto* weapon = renderer->FindAttachment("Weapon");
                if (weapon == nullptr)
                {
                    return false;
                }
                // AK74 のベイク後モデル座標。別モデルは銃口を推測せず従来の発射点へ戻す。
                if (std::filesystem::path(weapon->m_modelPath).filename() != "AK74.fbx")
                {
                    return false;
                }
                const Vector3 muzzleLocal{0.0f, 0.089f, -0.654f};
                return renderer->TryGetAttachmentWorldPoint("Weapon", muzzleLocal, _muzzle);
            }
            if (player->GetComponent<PlayerRendererComponent>() == nullptr)
            {
                return false;
            }
            const Transform& renderTransform = player->GetRenderTransform();
            const Vector3 localOffset{0.0f, PlayerPresentation::GetVisualViewOffset(GetVisualCrouchWeight(*player)),
                PlayerPresentation::FIRE_ORIGIN_FORWARD_OFFSET};
            _muzzle = renderTransform.m_position + Vector3::Transform(localOffset, renderTransform.m_rotation);
            return true;
        };
        m_shotTraceEffects.Draw(m_renderSystem.GetCamera(), ShotTraceEffects::Clock::now(), resolveMuzzle);
        if (isInterestRangeVisible)
        {
            m_renderSystem.DrawInterestRange(snapshotInterest.center,
                snapshotInterest.radius, snapshotInterest.hysteresis);
        }
#ifdef _DEBUG
        m_renderSystem.DrawColliderDebug(m_world);
        m_renderSystem.DrawShadowFrustum();
#endif
    }
    m_renderSystem.ResolveSceneToBackBuffer();

    if (m_debugGuiSystem.IsInitialized())
    {
        m_debugGuiSystem.BeginFrame();
        const float topInset = isCompactTelemetryVisible ? ClientDebugGui::TELEMETRY_HEIGHT : 0.0f;
        if (m_isFrontendEnabled)
        {
            if (m_frontendScene == CLIENT_FRONTEND_SCENE::GAME)
            {
                // 終了後は結果画面が勝敗と成績をまとめて描く。Tab押下中も前景HUDを重ねない。
                if (GetGamePhase() != CLIENT_GAME_PHASE::RESULTS)
                {
                    m_hudSystem.Render(*this, m_isFrontendPauseMenu, topInset);
                }
            }
            // F3の診断画面はタイトルとロビーでも開けます。全画面メニューは最背面なので手前に表示されます。
            m_clientDebugGui.Render(*this);
            RenderFrontend();
        }
        else
        {
            m_hudSystem.Render(*this, false, topInset);
            m_clientDebugGui.Render(*this);
        }
        if (isCompactTelemetryVisible)
        {
            m_clientDebugGui.RenderCompactTelemetry(*this);
        }
        m_debugGuiSystem.EndFrame();
    }

    m_renderSystem.EndFrame();
}
