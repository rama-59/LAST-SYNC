#include "MatchScoreHud.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "06-World/GameObject.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "HKClientRuntime/Presentation/UI/Layout/UiRect.h"
#include <algorithm>
#include <format>

namespace
{
    constexpr ImU32 BLUE = IM_COL32(115, 207, 255, 255);
    constexpr ImU32 RED = IM_COL32(255, 145, 139, 255);
    constexpr ImU32 GOLD = IM_COL32(247, 207, 135, 255);
    constexpr ImU32 PAPER = IM_COL32(240, 245, 247, 255);
    constexpr ImU32 MUTED = IM_COL32(178, 193, 202, 255);
    constexpr ImU32 PANEL = IM_COL32(18, 30, 37, 248);
    constexpr ImU32 ALLY_BG = IM_COL32(27, 63, 83, 255);
    constexpr ImU32 ENEMY_BG = IM_COL32(80, 44, 48, 255);

    /** @brief 指定した高さの中心に文字列を配置し、数値は右端にそろえます。 */
    void Label(ImDrawList& _draw, float _x, float _centerY, float _font, ImU32 _color,
        const std::string& _text, bool _right = false)
    {
        auto* font = ImGui::GetFont();
        const float x = _right ? _x - font->CalcTextSizeA(_font, FLT_MAX, 0, _text.c_str()).x : _x;
        _draw.AddText(font, _font, {x, _centerY - _font * 0.5f}, _color, _text.c_str());
    }
}

std::vector<HudScoreboardEntry> MatchScoreHud::CollectScores(const ClientRuntime& _runtime, ClientId _localClientId)
{
    // 一覧の配信がない接続では、ワールドに残っている参加者から成績を集める。
    std::vector<HudScoreboardEntry> entries;
    for (const PlayerScore& score : _runtime.GetPlayerScores())
    {
        entries.push_back({score.clientId, score.kills, score.deaths,
            score.clientId == _localClientId, score.isWinner});
    }
    if (entries.empty())
    {
        _runtime.GetWorld().ForEachObject([&](const GameObject& _object)
        {
            const PlayerState* state = GetPlayerState(_object);
            if (state == nullptr)
            {
                return;
            }
            entries.push_back({ state->m_clientIdValue, state->m_killCount, state->m_deathCount,
                state->m_clientIdValue == _localClientId, state->m_isMatchWinner });
        });
    }
    SortHudScoreboardEntries(entries);
    return entries;
}

/** @brief どちらの陣営に入った場合も、左の青を味方に固定します。 */
void MatchScoreHud::DrawTeamTotals(const MatchStatus& _status, const UiRect& _clock, const ImGuiViewport& _viewport)
{
    if (_status.ownTeam < 1 || _status.ownTeam > 2) return;
    auto& draw = *ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
    const float gap = 5.0f;
    const float sideRoom = (std::min)(_clock.m_min.x - _viewport.WorkPos.x,
        _viewport.WorkPos.x + _viewport.WorkSize.x - _clock.m_max.x) - 2 * gap;
    if (sideRoom < 30) return;
    const float w = (std::min)(sideRoom, 136.0f);
    const float h = (std::min)(46.0f, w * 0.42f);
    const float y = (_clock.m_min.y + _clock.m_max.y - h) * 0.5f;
    for (bool ally : {true, false})
    {
        const auto color = ally ? BLUE : RED;
        const float x = ally ? _clock.m_min.x - gap - w : _clock.m_max.x + gap;
        const auto score = _status.teamScores[ally ? _status.ownTeam - 1 : 2 - _status.ownTeam];
        draw.AddRectFilled({x,y}, {x+w,y+h}, ally ? ALLY_BG : ENEMY_BG, 3);
        draw.AddRectFilled({x,y+h-3}, {x+w,y+h}, color);
        Label(draw, x+w*0.08f, y+h*0.48f, h*0.36f, PAPER, ally ? "味方" : "敵");
        Label(draw, x+w*0.92f, y+h*0.48f, h*0.65f, color, std::to_string(score), true);
    }
}

/** @brief 戦闘サーバーから届いた名簿を自チーム、敵チームの順に並べます。 */
void MatchScoreHud::DrawBoard(const ClientRuntime& _runtime, const UiRect& _area)
{
    const auto& s = _runtime.GetMatchStatus();
    const bool solo = s.mode == 5;
    const float w = _area.m_max.x - _area.m_min.x;
    const float h = _area.m_max.y - _area.m_min.y;
    const float scale = (std::min)(w / 600.0f, h / 346.0f);
    if (scale <= 0) return;
    const float width = (solo ? 476.0f : 600.0f) * scale;
    const float height = (solo ? 170.0f : 146.0f + 50.0f * s.mode) * scale;
    const float x = _area.m_min.x + (w - width) * 0.5f;
    const float y = _area.m_min.y + (h - height) * 0.5f;
    auto& draw = *ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
    draw.AddRectFilled({x,y}, {x+width,y+height}, PANEL, 5);
    draw.AddRect({x,y}, {x+width,y+height}, IM_COL32(112, 132, 138, 255), 5);
    const auto text = [&](float px, float py, float font, ImU32 color, const std::string& value, bool right = false) {
        Label(draw, x+px*scale, y+py*scale, font*scale, color, value, right);
    };
    text(16, 23, 20, PAPER, solo ? "バトルロワイヤル　個人成績" : "チームデスマッチ");
    if (solo)
    {
        draw.AddLine({x+16*scale,y+48*scale}, {x+width-16*scale,y+48*scale}, GOLD);
        draw.AddLine({x+width/2,y+62*scale}, {x+width/2,y+height-18*scale}, IM_COL32(76, 92, 98, 255));
        text(24, 77, 16, MUTED, "与ダメージ");
        text(260, 77, 16, MUTED, "キル");
        text(24, 121, 44, GOLD, std::to_string(s.personalDamage));
        text(260, 121, 44, PAPER, std::to_string(s.personalKills));
        return;
    }
    const auto* player = _runtime.GetLocalPlayerSnapshot();
    const ClientId local = player ? player->m_clientIdValue : INVALID_CLIENT_ID;
    auto members = s.members;
    std::sort(members.begin(), members.begin()+s.memberCount, [](const auto& a, const auto& b) {
        if (a.kills != b.kills) return a.kills > b.kills;
        if (a.deaths != b.deaths) return a.deaths < b.deaths;
        return a.clientId < b.clientId;
    });
    text(584, 23, 16, MUTED, std::format("{} vs {}", s.mode, s.mode), true);
    for (bool ally : {true, false})
    {
        const auto team = ally ? s.ownTeam : 3 - s.ownTeam;
        const auto color = ally ? BLUE : RED;
        const float top = ally ? 48.0f : 93.0f + 25.0f * s.mode;
        draw.AddRectFilled({x+12*scale,y+top*scale}, {x+width-12*scale,y+(top+26)*scale}, ally ? ALLY_BG : ENEMY_BG);
        text(22, top+13, 16, color, std::format("{}   {}", ally ? "味方" : "敵", s.teamScores[team-1]));
        text(448, top+13, 14, PAPER, "キル", true);
        text(568, top+13, 14, PAPER, "デス", true);
        float row = top + 41;
        for (std::size_t i=0; i<s.memberCount; ++i)
        {
            const auto& member = members[i];
            if (member.team != team) continue;
            const bool self = member.clientId == local;
            text(24, row, 16, self ? BLUE : PAPER, std::format("P{}{}",member.clientId,self ? "　(自分)" : ""));
            text(448, row, 16, PAPER, std::to_string(member.kills), true);
            text(568, row, 16, MUTED, std::to_string(member.deaths), true);
            row += 25;
        }
    }
}

/** @brief バトルロワイヤルの観戦対象を画面下部に表示します。 */
void MatchScoreHud::DrawSpectator(const ClientRuntime& _runtime, const ImGuiViewport& _viewport)
{
    if (!IsValidClientId(_runtime.GetSpectatedClientId())) return;
    const std::string caption = std::format("観戦中   P{}", _runtime.GetSpectatedClientId());
    auto& draw = *ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
    const auto size = ImGui::CalcTextSize(caption.c_str());
    const float x = _viewport.WorkPos.x + (_viewport.WorkSize.x - size.x) * 0.5f;
    const float y = _viewport.WorkPos.y + _viewport.WorkSize.y - 48;
    draw.AddRectFilled({x-16,y-6}, {x+size.x+16,y+size.y+6}, PANEL, 4);
    draw.AddText({x,y}, PAPER, caption.c_str());
}
