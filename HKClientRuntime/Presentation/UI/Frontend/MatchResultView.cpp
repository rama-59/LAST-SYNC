#include "MatchResultView.h"
#include "FrontendWidgets.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKClientRuntime/Presentation/UI/Hud/MatchScoreHud.h"
#include <algorithm>
#include <format>

namespace
{
    using namespace FrontendWidgets;

    const char* ResultTitle(const ClientRuntime& _runtime)
    {
        const auto* player = _runtime.GetLocalPlayerSnapshot();
        if (player == nullptr)
        {
            // 自分の終了情報がなければ、敗北と決め付けない。
            return "MATCH OVER";
        }
        if (_runtime.IsTeamMatchDraw())
        {
            return "DRAW";
        }
        return player->m_isMatchWinner ? "VICTORY" : "DEFEAT";
    }

    void DrawScoreRow(const ClientRuntime& _runtime, const HudScoreboardEntry& _entry)
    {
        ImGui::TableNextRow();
        if (_entry.m_isLocalPlayer)
        {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(45, 22, 5, 255));
        }
        ImGui::TableSetColumnIndex(0);
        const auto name = _runtime.GetPlayerDisplayName(_entry.m_clientIdValue);
        const auto label = name.empty() ? std::format("P{}", _entry.m_clientIdValue) : std::string(name);
        if (_entry.m_isLocalPlayer)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, TITLE_GOLD);
            ImGui::TextUnformatted("自分");
            ImGui::PopStyleColor();
            ImGui::SameLine();
        }
        if (_entry.m_isMatchWinner)
        {
            ImGui::TextUnformatted("WIN");
            ImGui::SameLine();
        }
        ImGui::TextUnformatted(label.c_str());
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%u", _entry.m_killCount);
        ImGui::TableSetColumnIndex(2);
        ImGui::Text("%u", _entry.m_deathCount);
    }

    // チームの合計は途中退出した参加者の分も含むため、名簿から再計算しない。
    void DrawTeamRows(const ClientRuntime& _runtime, ClientId _localId)
    {
        const auto& match = _runtime.GetMatchStatus();
        for (const bool isAlly : {true, false})
        {
            const int team = isAlly ? match.ownTeam : 3 - match.ownTeam;
            ImGui::TableNextRow();
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(10, 15, 22, 255));
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%s    %u", isAlly ? "味方" : "敵", match.teamScores[team - 1]);

            std::vector<HudScoreboardEntry> entries;
            for (std::size_t index = 0; index < match.memberCount; ++index)
            {
                const auto& member = match.members[index];
                if (member.team != team)
                {
                    continue;
                }
                entries.push_back({member.clientId, member.kills, member.deaths, member.clientId == _localId, false});
            }
            SortHudScoreboardEntries(entries);
            for (const auto& entry : entries)
            {
                DrawScoreRow(_runtime, entry);
            }
        }
    }

    void DrawStandings(const ClientRuntime& _runtime)
    {
        const auto* player = _runtime.GetLocalPlayerSnapshot();
        const ClientId localId = player ? player->m_clientIdValue : INVALID_CLIENT_ID;
        constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_PadOuterX;
        if (!ImGui::BeginTable("##Standings", 3, FLAGS, ImGui::GetContentRegionAvail()))
        {
            return;
        }
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("プレイヤー", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("キル", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("デス", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        if (_runtime.GetMatchStatus().mode == 0)
        {
            const auto entries = MatchScoreHud::CollectScores(_runtime, localId);
            for (const auto& entry : entries)
            {
                DrawScoreRow(_runtime, entry);
            }
        }
        else
        {
            DrawTeamRows(_runtime, localId);
        }
        ImGui::EndTable();
    }

    void DrawPersonalStats(const MatchStatus& _match)
    {
        if (ImGui::BeginTable("##PersonalStats", 2, ImGuiTableFlags_SizingStretchSame))
        {
            ImGui::TableNextColumn();
            Caption("与ダメージ", TITLE_MUTED);
            Heading(std::to_string(_match.personalDamage).c_str(), 42.0f);
            ImGui::TableNextColumn();
            Caption("キル", TITLE_MUTED);
            Heading(std::to_string(_match.personalKills).c_str(), 42.0f);
            ImGui::EndTable();
        }
    }
}

bool MatchResultView::Draw(const ClientRuntime& _runtime)
{
    using namespace FrontendWidgets;
    const auto* viewport = ImGui::GetMainViewport();
    const auto origin = viewport->WorkPos;
    const auto size = viewport->WorkSize;
    const auto& match = _runtime.GetMatchStatus();
    const bool isRoyale = match.mode == 5;
    const float width = (std::min)(size.x - 24.0f, isRoyale ? 520.0f : 680.0f);
    float preferredHeight = 580.0f;
    if (isRoyale)
    {
        preferredHeight = 310.0f;
    }
    else if (match.mode != 0)
    {
        // 表見出し、両チームの小計、参加人数に合わせてカードを縮める。
        preferredHeight = 320.0f + 32.0f * match.memberCount;
    }
    const float height = (std::min)(size.y - 24.0f, preferredHeight);
    ImGui::GetBackgroundDrawList()->AddRectFilled(origin, {origin.x + size.x, origin.y + size.y},
        IM_COL32(0, 1, 3, 165));
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({width, height});
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(1, 2, 4, 249));
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, IM_COL32(5, 8, 13, 255));
    ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, IM_COL32(4, 6, 10, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22, 20});
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, {10, height < 555.0f ? 4.0f : 7.0f});
    constexpr ImGuiWindowFlags FLAGS = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("##MatchResult", nullptr, FLAGS);
    const auto position = ImGui::GetWindowPos();
    ImGui::GetWindowDrawList()->AddRectFilled(position, {position.x + width, position.y + 4}, TITLE_GOLD);

    // 成績欄の高さだけを可変にし、全員を表示できない場合も退出ボタンを固定する。
    const bool isCompact = height < 380.0f;
    Heading(ResultTitle(_runtime), isCompact ? 34.0f : 48.0f, TITLE_GOLD);
    std::string mode = "個人戦";
    if (isRoyale)
    {
        mode = "バトルロワイヤル";
    }
    else if (match.mode != 0)
    {
        mode = std::format("チームデスマッチ   {} 対 {}", match.mode, match.mode);
    }
    Caption(mode.c_str(), TITLE_MUTED);
    ImGui::BeginChild("##ResultDetails", {0, -TITLE_PRIMARY_HEIGHT - ImGui::GetStyle().ItemSpacing.y});
    if (isRoyale)
    {
        DrawPersonalStats(match);
    }
    else
    {
        if (ImGui::IsWindowAppearing())
        {
            // 直前の試合で下まで読んでいても、新しい試合は表の先頭から開く。
            ImGui::SetNextWindowScroll({0, 0});
        }
        DrawStandings(_runtime);
    }
    ImGui::EndChild();
    const bool isLeaving = TitleMenuButton("ロビーに戻る", ImGui::GetContentRegionAvail().x, BUTTON_KIND::PRIMARY);
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);
    return isLeaving;
}
