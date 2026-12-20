#pragma once

#include <vector>
#include <span>
#include <string>
#include "99-ThirdParty/Include/imgui/imgui.h"

struct MapData;
struct MatchStatus;
struct PlayerStateSnapshot;
class SceneCamera;

/** @brief 読み込んだ戦場の平面図と、バトロワの安置境界を表示します。 */
class BattleRoyaleMap
{
public:
    /** @brief 読み込みが確定したマップから地面・道路・建物の平面図を更新します。 */
    void SetTerrain(const MapData& _map);
    /** @brief 自分を中心とした小地図または戦場全体の地図に、現在地と安全圏を描きます。 */
    void Draw(const MatchStatus& _status, const PlayerStateSnapshot& _player,
        const SceneCamera& _camera, const ImGuiViewport& _viewport, bool _expanded, float _topInset,
        std::span<const ImVec2> _teammates = {}) const;
    /** @brief サーバーが通知した残り人数を画面の右上に表示します。 */
    static void DrawAliveCount(const MatchStatus& _status, const ImGuiViewport& _viewport, float _topInset);
    /** @brief 半透明の青い壁と境界線を戦場の深度に従って描きます。 */
    static void DrawWorldBoundary(const MatchStatus& _status);
private:
    struct Footprint
    {
        ImVec2 minXZ;
        ImVec2 maxXZ;
        ImU32 color;
    };
    std::vector<Footprint> m_terrain;
    ImVec2 m_mapCenter{};
    float m_mapHalfExtent = 50.0f;
    std::string m_mapName;
};

