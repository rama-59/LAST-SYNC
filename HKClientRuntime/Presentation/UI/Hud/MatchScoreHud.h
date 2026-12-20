#pragma once

#include "HudState.h"

struct MatchStatus;
struct UiRect;
struct ImGuiViewport;
class ClientRuntime;

namespace MatchScoreHud
{
    /** @brief 個人戦のスコアボードと結果画面で同じ成績・並び順を使います。 */
    std::vector<HudScoreboardEntry> CollectScores(const ClientRuntime& _runtime, ClientId _localClientId);

    /** @brief 時計の左右に自チームと敵チームの得点を表示します。 */
    void DrawTeamTotals(const MatchStatus& _status, const UiRect& _clock, const ImGuiViewport& _viewport);
    /** @brief チーム別の全員の成績、またはバトロワの個人成績を描きます。 */
    void DrawBoard(const ClientRuntime& _runtime, const UiRect& _area);
    /** @brief バトルロワイヤルで観戦中のプレイヤーを表示します。 */
    void DrawSpectator(const ClientRuntime& _runtime, const ImGuiViewport& _viewport);
}
