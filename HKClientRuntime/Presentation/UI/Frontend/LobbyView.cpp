#include "LobbyView.h"
#include "FrontendWidgets.h"
#include "HKClientRuntime/Network/Lobby/LobbyProtocol.h"
#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>

namespace
{
    struct MatchModeDisplay
    {
        const char* name;
        const char* summary;
        const char* rules;
    };

    constexpr MatchModeDisplay MATCH_MODES[] = {
        { "個人戦", "5分 / フリーフォーオール", "個人のキル数で競う / 人数・マップはロビー設定" },
        { "1対1", "3分 / 2人で開始", "マップは試合ごとに決定 / 合計キル数で勝敗判定 / リスポーンあり" },
        { "2対2", "3分 / 4人で開始", "マップは試合ごとに決定 / チーム合計キル数で勝敗判定 / リスポーンあり" },
        { "3対3", "3分 / 6人で開始", "マップは試合ごとに決定 / チーム合計キル数で勝敗判定 / リスポーンあり" },
        { "4対4", "3分 / 8人で開始", "マップは試合ごとに決定 / チーム合計キル数で勝敗判定 / リスポーンあり" },
        { "バトルロワイヤル", "100人で開始", "マップは試合ごとに決定 / 最後の生存者が勝利 / リング収縮あり" },
    };
    static_assert(std::size(MATCH_MODES) == LobbyClient::MATCH_MODE_COUNT);

    // モード名と待機人数を分け、参加操作をロックした後も選択中の形式を強調する。
    bool DrawModeCard(int _mode, bool _isSelected, bool _isLocked, float _width, float _height,
                      std::optional<std::uint32_t> _readyCount)
    {
        using namespace FrontendWidgets;
        ImGui::PushID(_mode);
        ImGui::PushStyleColor(ImGuiCol_Button, _isSelected ? IM_COL32(13, 9, 5, 250) : IM_COL32(5, 8, 13, 230));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(19, 25, 35, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(44, 23, 7, 255));
        ImGui::BeginDisabled(_isLocked);
        const bool isPressed = ImGui::Button("##Mode", {_width, _height});
        ImGui::EndDisabled();
        ImGui::PopStyleColor(3);

        const auto lo = ImGui::GetItemRectMin();
        const auto hi = ImGui::GetItemRectMax();
        auto* draw = ImGui::GetWindowDrawList();
        if (_isSelected)
        {
            draw->AddRect(lo, hi, TITLE_GOLD, 0, 0, 1.5f);
            draw->AddQuadFilled(lo, {lo.x + 12, lo.y}, {lo.x + 4, hi.y}, {lo.x, hi.y}, TITLE_GOLD);
        }

        std::string waiting = "待機 --";
        ImU32 waitingColor = TITLE_MUTED;
        if (_readyCount)
        {
            waiting = std::format("待機 {}人", *_readyCount);
            if (*_readyCount != 0)
            {
                waitingColor = TITLE_GOLD;
            }
        }
        const float center = (lo.y + hi.y) * 0.5f;
        const float right = hi.x - 16.0f;
        const float countX = right - ImGui::CalcTextSize(waiting.c_str()).x;
        draw->PushClipRect({lo.x + 17, lo.y}, {right, hi.y}, true);
        draw->AddText({countX, center - 21}, waitingColor, waiting.c_str());
        draw->PushClipRect(lo, {countX - 6, hi.y}, true);
        const float nameSize = std::clamp((std::min)(_width * 0.09f, _height * 0.41f), 22.0f, 34.0f);
        ImGui::PushFont(nullptr, nameSize);
        draw->AddText({lo.x + 18, center - nameSize}, _isSelected ? TITLE_GOLD : IM_COL32_WHITE, MATCH_MODES[_mode].name);
        ImGui::PopFont();
        draw->PopClipRect();
        draw->AddText({lo.x + 18, center + 7}, TITLE_MUTED, MATCH_MODES[_mode].summary);
        draw->PopClipRect();
        ImGui::PopID();
        return isPressed;
    }
}

// 受理されたチャット本文を入力欄から取り除きます。
void LobbyView::ConfirmChatSubmitted()
{
    chatInput.fill(0);
}

// ロビーの情報とルール選択を描画し、通信を伴う操作をRuntimeへ返します。
LobbyView::Result LobbyView::Draw(const LobbyClient::State& _state, const std::string& _status, bool _isPending,
                                  bool _isConnectingBattle, bool _isLoading)
{
    Result result;

    if (connectionId != _state.playerId)
    {
        // 新しいロビー参加では、以前の入力途中の本文やスクロール追従情報を持ち越さない。
        connectionId = _state.playerId;
        chatInput.fill(0);
        lastChatCount = 0;
        lastChatTime = 0;
        lastChatRejectionCount = 0;
    }

    if (lastChatRejectionCount != _state.chatRejectionCount)
    {
        lastChatRejectionCount = _state.chatRejectionCount;
        // 送信できなかった本文を戻す。既に次の文を入力中なら上書きしない。
        if (_state.chatRejectionCount != 0 && chatInput[0] == '\0')
        {
            const std::size_t copyLength = (std::min)(_state.rejectedChatText.size(), chatInput.size() - 1);
            std::copy_n(_state.rejectedChatText.data(), copyLength, chatInput.data());
            chatInput[copyLength] = '\0';
        }
    }

    // 横幅が不足する場合は縦配置へ切り替え、画面全体の縦スクロールを許可します。
    const auto* viewport = ImGui::GetMainViewport();
    const auto origin = viewport->Pos;
    const auto size = viewport->Size;
    const float margin = std::clamp(size.x * 0.025f, 12.0f, 40.0f);
    const float contentWidth = (std::max)(1.0f, (std::min)(1480.0f, size.x - margin * 2.0f));
    const float left = origin.x + (size.x - contentWidth) * 0.5f;
    // 大画面ではロゴと本文を一緒に中央へ寄せ、モード一覧と参加操作の間を空けすぎない。
    const float top = origin.y + (std::max)(0.0f, (size.y - 836.0f) * 0.5f);
    const bool isCompact = size.y < 620.0f;
    const float buttonWidth = (std::min)(100.0f, contentWidth * 0.25f);
    const float logoWidth = (std::min)(215.0f, contentWidth * 0.39f);
    auto* draw = ImGui::GetWindowDrawList();
    FrontendWidgets::DrawLogo(*draw, {left, top + 42.0f - logoWidth * 0.072f}, logoWidth);
    if (contentWidth > 560.0f)
    {
        ImGui::SetCursorScreenPos({left + logoWidth + 22.0f, top + 28.0f});
        FrontendWidgets::Heading("ロビー", 28.0f);
    }
    ImGui::SetCursorScreenPos({left + contentWidth - buttonWidth * 2 - 10, top + 24.0f});
    if (FrontendWidgets::TitleMenuButton("戻る", buttonWidth, FrontendWidgets::BUTTON_KIND::BACK))
    {
        result.action = ACTION::BACK;
    }
    ImGui::SameLine();
    if (FrontendWidgets::TitleMenuButton("設定", buttonWidth))
    {
        result.action = ACTION::SETTINGS;
    }

    const float bodyTop = isCompact ? 72.0f : 84.0f;
    const float bottom = isCompact ? 12.0f : margin;
    ImGui::SetCursorScreenPos({left, top + bodyTop});
    const float bodyHeight = std::clamp(size.y - bodyTop - bottom, 1.0f, 740.0f);
    ImGui::BeginChild("##LobbyBody", {contentWidth, bodyHeight});
    const float bodyWidth = ImGui::GetContentRegionAvail().x;
    const bool isWide = bodyWidth >= 870.0f;
    constexpr float GAP = 20.0f;
    const float matchWidth = isWide ? (bodyWidth - GAP) * 0.62f : bodyWidth;
    const float panelHeight = (std::max)(356.0f, bodyHeight);
    const float padding = isCompact ? 12.0f : 20.0f;
    const float spacing = isCompact ? 6.0f : 12.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {padding, padding});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {10.0f, spacing});
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    constexpr ImGuiChildFlags PANEL_FLAGS = ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, FrontendWidgets::TITLE_PANEL);
    ImGui::BeginChild("##LobbyMatch", {matchWidth, panelHeight}, PANEL_FLAGS);
    ImGui::PopStyleColor();
    FrontendWidgets::Heading("対戦形式", 30.0f);

    const bool isModeLocked = _isPending || _isConnectingBattle || _isLoading ||
        _state.phase != LobbyClient::Phase::Idle;
    // 一覧と参加操作を分け、モードが増えても主操作をスクロールの外に保ちます。
    const float actionHeight = isCompact ? 124.0f : 148.0f;
    ImGui::BeginChild("##LobbyModes", {0.0f, -actionHeight});
    const float modeWidth = ImGui::GetContentRegionAvail().x;
    const int columns = modeWidth >= 470.0f ? 2 : 1;
    const float cardWidth = (modeWidth - (columns - 1) * ImGui::GetStyle().ItemSpacing.x) / columns;
    const float cardHeight = std::clamp((ImGui::GetContentRegionAvail().y -
        spacing * 2 - 1.0f) / 3, 54.0f, 158.0f);
    for (int mode = 0; mode < static_cast<int>(std::size(MATCH_MODES)); ++mode)
    {
        if (mode % columns != 0)
        {
            ImGui::SameLine();
        }
        std::optional<std::uint32_t> readyCount;
        if (_state.readyCountByMode)
        {
            readyCount = (*_state.readyCountByMode)[mode];
        }
        else if (mode == selectedMatchMode)
        {
            if (_state.phase == LobbyClient::Phase::Queued)
            {
                // 旧ロビーの待機中の人数は、参加した形式のカードだけに使う。
                readyCount = _state.readyCount;
            }
        }
        if (DrawModeCard(mode, selectedMatchMode == mode, isModeLocked, cardWidth, cardHeight, readyCount))
        {
            selectedMatchMode = mode;
        }
    }
    ImGui::EndChild();
    result.matchMode = static_cast<std::uint8_t>(selectedMatchMode);

    // 長いルールや状態文も、低い画面では操作領域内でスクロールできます。
    ImGui::BeginChild("##LobbyMatchAction", ImVec2(0.0f, -FrontendWidgets::TITLE_PRIMARY_HEIGHT - spacing));
    ImGui::Separator();
    ImGui::Text("選択中　%s", MATCH_MODES[selectedMatchMode].name);
    if (_state.phase == LobbyClient::Phase::Queued)
    {
        if (_state.forceStartDeadline)
        {
            ImGui::SameLine(0.0f, 16.0f);
            const auto remaining = *_state.forceStartDeadline - std::chrono::steady_clock::now();
            if (remaining > std::chrono::steady_clock::duration::zero())
            {
                const auto seconds = std::chrono::ceil<std::chrono::seconds>(remaining).count();
                const auto label = std::format("BOT補充で強制開始まで {}秒", seconds);
                FrontendWidgets::Caption(label.c_str(), FrontendWidgets::TITLE_GOLD);
            }
            else
            {
                FrontendWidgets::Caption("強制開始の順番待ち", FrontendWidgets::TITLE_GOLD);
            }
        }
    }
    FrontendWidgets::Caption(MATCH_MODES[selectedMatchMode].rules, FrontendWidgets::TITLE_MUTED);
    ImGui::EndChild();

    const bool isReserved =
        _state.phase == LobbyClient::Phase::Preparing || _state.phase == LobbyClient::Phase::Assigned;

    // 応答前の連打と予約確定後の解除を画面側でも防ぐ。最終判断はサーバーが行う。
    ImGui::BeginDisabled(_isPending || _isConnectingBattle || _isLoading || isReserved);
    if (!_state.isConnected)
    {
        // 切断後のReady送信には参加IDがないため、先に新しいロビー接続を要求する。
        if (FrontendWidgets::TitleMenuButton("ロビーへ再接続", ImGui::GetContentRegionAvail().x, FrontendWidgets::BUTTON_KIND::PRIMARY))
        {
            result.action = ACTION::RECONNECT;
        }
    }
    else if (_state.phase == LobbyClient::Phase::Queued)
    {
        // キューで待機中の参加者だけが、同じ操作領域からReadyを解除できる。
        if (FrontendWidgets::TitleMenuButton("マッチングをキャンセル", ImGui::GetContentRegionAvail().x, FrontendWidgets::BUTTON_KIND::BACK))
        {
            result.action = ACTION::CANCEL;
        }
    }
    else
    {
        // 操作できない理由の優先順位を明示し、入れ子の条件式で状態を省略しない。
        const char* label = "マッチングに参加";
        if (_isConnectingBattle)
        {
            label = "戦闘サーバーへ接続中";
        }
        else if (isReserved)
        {
            label = "マッチ確定 / 接続準備中";
        }
        else if (_isLoading)
        {
            label = "アセット読み込み中";
        }
        else if (_isPending)
        {
            label = "応答待ち";
        }

        if (FrontendWidgets::TitleMenuButton(label, ImGui::GetContentRegionAvail().x, FrontendWidgets::BUTTON_KIND::PRIMARY))
        {
            result.action = ACTION::READY;
        }
    }
    ImGui::EndDisabled();

    ImGui::EndChild();
    if (isWide)
    {
        ImGui::SameLine(0.0f, GAP);
    }
    const float sideWidth = isWide ? bodyWidth - matchWidth - GAP : bodyWidth;
    const float sideHeight = isWide ? panelHeight : 540.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, FrontendWidgets::TITLE_PANEL);
    ImGui::BeginChild("##LobbySocial", ImVec2(sideWidth, sideHeight), PANEL_FLAGS);
    ImGui::PopStyleColor();
    FrontendWidgets::Heading("プレイヤー", 26.0f);
    ImGui::PushFont(nullptr, 24.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, FrontendWidgets::TITLE_GOLD);
    ImGui::TextWrapped("%s", _state.playerName.empty() ? "参加情報を取得中" : _state.playerName.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
    if (_state.isConnected)
    {
        if (_state.isLatencyKnown)
        {
            ImGui::Text("接続済み / %ums", _state.rttMilliseconds);
        }
        else
        {
            ImGui::TextUnformatted("接続済み / --ms");
        }
    }
    else
    {
        ImGui::TextUnformatted(_state.phase == LobbyClient::Phase::Connecting ? "ロビーへ接続中" : "ロビーから切断されています");
    }
    ImGui::Text("ロビー参加人数: %u人", _state.participantCount);
    // 状態文の高さを制限し、複数の長いエラーでもチャット入力を押し出しません。
    if (!_status.empty() || !_state.message.empty())
    {
        ImGui::BeginChild("##LobbyNotice", ImVec2(0.0f, 66.0f));
        if (!_status.empty())
        {
            FrontendWidgets::Caption(_status.c_str(), FrontendWidgets::ERROR_TEXT_COLOR);
        }
        if (!_state.message.empty() && _state.message != _status)
        {
            FrontendWidgets::Caption(_state.message.c_str(), FrontendWidgets::ERROR_TEXT_COLOR);
        }
        ImGui::EndChild();
    }
    ImGui::Separator();
    FrontendWidgets::Heading("ロビーチャット", 26.0f);
    const float inputHeight = ImGui::GetFrameHeightWithSpacing() + 4.0f;
    ImGui::BeginChild("##LobbyChatMessages", ImVec2(0.0f, -inputHeight));
    const bool isAtBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;

    for (const auto& message : _state.chatMessages)
    {
        const auto timestamp = static_cast<std::time_t>(message.unixSeconds);
        std::tm time{};
        localtime_s(&time, &timestamp);
        ImGui::TextWrapped("[%02d:%02d] %s: %s", time.tm_hour, time.tm_min, message.name.c_str(), message.text.c_str());
    }
    std::uint32_t lastMessageTime = 0;
    if (!_state.chatMessages.empty())
    {
        // 空の履歴では末尾を参照できないため、投稿がある場合だけ更新判定に使う。
        lastMessageTime = _state.chatMessages.back().unixSeconds;
    }

    if (isAtBottom)
    {
        if (lastChatCount != _state.chatMessages.size())
        {
            // 過去ログを読んでいる間は位置を奪わず、末尾を見ている場合だけ新着へ追従する。
            ImGui::SetScrollHereY(1.0f);
        }
        else if (lastChatTime != lastMessageTime)
        {
            // 過去ログを読んでいる間は位置を奪わず、末尾を見ている場合だけ新着へ追従する。
            ImGui::SetScrollHereY(1.0f);
        }
    }
    lastChatCount = _state.chatMessages.size();
    lastChatTime = lastMessageTime;
    ImGui::EndChild();

    // 戦闘接続中はロビー操作を固定する。Enterと送信ボタンは同じ本文検証を通す。
    ImGui::BeginDisabled(!_state.isConnected || _isConnectingBattle || _state.isChatPending);
    ImGui::SetNextItemWidth((std::max)(80.0f, ImGui::GetContentRegionAvail().x - 76.0f));
    const bool isEntered =
        ImGui::InputTextWithHint("##LobbyChatInput", "メッセージを入力", chatInput.data(), chatInput.size(),
                                 ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const bool isValid = LobbyProtocol::IsChatValid(chatInput.data());
    ImGui::BeginDisabled(!isValid);
    const bool isClicked = ImGui::Button("送信", ImVec2(64, 0));
    ImGui::EndDisabled();
    if (isValid)
    {
        if (isEntered)
        {
            // 入力の受け渡しだけを行い、サーバーから届くまで表示履歴には追加しない。
            result.chat = chatInput.data();
        }
        else if (isClicked)
        {
            // 入力の受け渡しだけを行い、サーバーから届くまで表示履歴には追加しない。
            result.chat = chatInput.data();
        }
    }
    ImGui::EndDisabled();
    ImGui::EndChild();

    ImGui::PopStyleVar(3);
    ImGui::EndChild();
    return result;
}
