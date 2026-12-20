#include "BattleRoyaleMap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include "13-Render/Camera/SceneCamera.h"
#include "13-Render/Core/Geometory.h"
#include "HKGameShared/Network/MatchStatus.h"
#include "HKGameShared/World/Map/MapData.h"
#include "HKGameShared/World/PlayerStateSnapshot.h"

namespace
{
    // 原点を中心に開始半径410 mまでを収め、収縮中も地図の縮尺を固定します。
    constexpr float MAP_HALF_EXTENT = 425.0f;
    constexpr ImU32 RING = IM_COL32(72, 239, 255, 255);
    constexpr ImU32 PLAYER = IM_COL32(255, 213, 106, 255);
    constexpr ImU32 INK = IM_COL32(10, 24, 29, 255);
    constexpr int SEGMENTS = 128;

    /** @brief 地図マスクと3D境界で共有する単位円の頂点を返します。 */
    const std::array<ImVec2, SEGMENTS + 1>& CirclePoints()
    {
        static const auto points = [] {
            std::array<ImVec2, SEGMENTS + 1> circle{};
            for (int i = 0; i < SEGMENTS; ++i)
            {
                const float angle = 2.0f * std::numbers::pi_v<float> * i / SEGMENTS;
                circle[i] = {std::cos(angle), std::sin(angle)};
            }
            circle.back() = circle.front();
            return circle;
        }();
        return points;
    }

    /** @brief 円と正方形の間を半透明で塗り、安全圏の外でも地形を読めるようにします。 */
    void ShadeOutside(ImDrawList& _draw, ImVec2 _center, float _halfSize, float _radius)
    {
        constexpr auto danger = IM_COL32(194, 55, 83, 145);
        const auto flags = _draw.Flags;
        _draw.Flags &= ~ImDrawListFlags_AntiAliasedFill;
        const auto& unit = CirclePoints();
        const auto point = [_center](ImVec2 dir, float length) {
            return ImVec2(_center.x + dir.x * length, _center.y + dir.y * length);
        };
        const auto outer = [&](ImVec2 dir) {
            return point(dir, _halfSize / (std::max)(std::abs(dir.x), std::abs(dir.y)));
        };
        for (int i = 0; i < SEGMENTS; ++i)
        {
            _draw.AddQuadFilled(point(unit[i], _radius), outer(unit[i]), outer(unit[i + 1]),
                point(unit[i + 1], _radius), danger);
        }
        _draw.Flags = flags;
    }

    /** @brief 圏外から安全圏へ向く水平方角と距離を、カメラに合わせた矢印で表示します。 */
    void DrawReturnDirection(ImDrawList& _draw, const SceneCamera& _camera,
        const ImGuiViewport& _viewport, ImVec2 _towardCenter, float _outside)
    {
        const float distance = std::hypot(_towardCenter.x, _towardCenter.y);
        if (distance <= 0.0f) return;
        const auto forward = _camera.GetHorizontalForward();
        const auto right = _camera.GetHorizontalRight();
        const ImVec2 direction(
            (_towardCenter.x * right.x + _towardCenter.y * right.z) / distance,
            -(_towardCenter.x * forward.x + _towardCenter.y * forward.z) / distance);
        char text[96]{};
        std::snprintf(text, sizeof(text), "安全地帯へ  %.0f m", std::ceil(_outside));
        const float font = ImGui::GetFontSize() * 1.15f;
        const auto label = ImGui::GetFont()->CalcTextSizeA(font, FLT_MAX, 0.0f, text);
        const float width = label.x + 78.0f;
        const ImVec2 origin(_viewport.WorkPos.x + (_viewport.WorkSize.x - width) * .5f,
            _viewport.WorkPos.y + 76.0f);
        const float height = (std::max)(48.0f, label.y + 18.0f);
        _draw.AddRectFilled(origin, {origin.x + width, origin.y + height}, INK, 5.0f);
        _draw.AddRect(origin, {origin.x + width, origin.y + height}, IM_COL32(255, 128, 112, 255), 5.0f, 0, 2.0f);
        const ImVec2 center(origin.x + 29.0f, origin.y + height * .5f);
        const ImVec2 tip(center.x + direction.x * 17.0f, center.y + direction.y * 17.0f);
        const ImVec2 base(center.x - direction.x * 9.0f, center.y - direction.y * 9.0f);
        _draw.AddCircle(center, 21.0f, IM_COL32(72, 239, 255, 100), 32, 1.0f);
        _draw.AddTriangleFilled(tip, {base.x - direction.y * 9.0f, base.y + direction.x * 9.0f},
            {base.x + direction.y * 9.0f, base.y - direction.x * 9.0f}, RING);
        _draw.AddText(ImGui::GetFont(), font, {origin.x + 59.0f, origin.y + (height - label.y) * .5f},
            IM_COL32_WHITE, text);
    }
}

/** @brief マップの地形・障害物を上から見た外接矩形を読み込み時に一度だけ抽出します。 */
void BattleRoyaleMap::SetTerrain(const MapData& _map)
{
    m_terrain.clear();
    m_mapName = _map.m_name;
    ImVec2 boundsMin(FLT_MAX, FLT_MAX), boundsMax(-FLT_MAX, -FLT_MAX);
    std::vector<const MapObjectData*> ordered;
    for (const auto& item : _map.m_objects)
    {
        if (item.m_type != MAP_OBJECT_TYPE::PLAYER_SPAWN &&
            (item.m_hasCollision || item.m_name == "Foundation" || item.m_name.starts_with("Street")))
            ordered.push_back(&item);
    }
    // 低い地面から重ねて、壁や建物の輪郭を地図の上面に残します。
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) {
        return a->m_position.y + a->m_scale.y * 0.5f < b->m_position.y + b->m_scale.y * 0.5f;
    });
    for (const auto* source : ordered)
    {
        const auto& item = *source;
        ImU32 color;
        if (item.m_name == "Foundation") color = IM_COL32(66, 83, 77, 255);
        else if (item.m_name.starts_with("Street")) color = IM_COL32(33, 52, 57, 255);
        else if (item.m_name.ends_with("_Depot")) color = IM_COL32(191, 178, 139, 255);
        else if (item.m_name.ends_with("_Freight")) color = IM_COL32(134, 151, 132, 255);
        else if (item.m_name.starts_with("BeaconCrown")) color = IM_COL32(254, 203, 121, 255);
        else color = ImGui::ColorConvertFloat4ToU32({item.m_color.x, item.m_color.y, item.m_color.z, 1.0f});
        const auto& p = item.m_position;
        const auto& s = item.m_scale;
        const float yaw = item.m_rotationDegrees.y * std::numbers::pi_v<float> / 180.0f;
        const float halfX = (std::abs(s.x * std::cos(yaw)) + std::abs(s.z * std::sin(yaw))) * 0.5f;
        const float halfZ = (std::abs(s.x * std::sin(yaw)) + std::abs(s.z * std::cos(yaw))) * 0.5f;
        const ImVec2 lo(p.x - halfX, p.z - halfZ), hi(p.x + halfX, p.z + halfZ);
        m_terrain.push_back({lo, hi, color});
        boundsMin.x = (std::min)(boundsMin.x, lo.x);
        boundsMin.y = (std::min)(boundsMin.y, lo.y);
        boundsMax.x = (std::max)(boundsMax.x, hi.x);
        boundsMax.y = (std::max)(boundsMax.y, hi.y);
    }
    m_mapCenter = {};
    m_mapHalfExtent = 50.0f;
    if (!m_terrain.empty())
    {
        m_mapCenter = {(boundsMin.x + boundsMax.x) * 0.5f, (boundsMin.y + boundsMax.y) * 0.5f};
        m_mapHalfExtent = (std::max)({boundsMax.x - boundsMin.x, boundsMax.y - boundsMin.y, 10.0f}) * 0.55f;
    }
}

/** @brief サーバーから届いた生存者数を、地図の開閉にかかわらず右上に表示します。 */
void BattleRoyaleMap::DrawAliveCount(const MatchStatus& _status, const ImGuiViewport& _viewport, float _topInset)
{
    const float font = ImGui::GetFontSize();
    const float margin = 16.0f;
    char number[12]{};
    std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(_status.aliveCount));
    const ImVec2 labelSize = ImGui::CalcTextSize("残り人数");
    const float numberSize = font * 1.65f;
    const float digitsWidth = ImGui::GetFont()->CalcTextSizeA(numberSize, FLT_MAX, 0.0f, "100").x;
    const float right = _viewport.WorkPos.x + _viewport.WorkSize.x - margin;
    const float top = _viewport.WorkPos.y + _topInset + margin;
    const float height = numberSize + 12.0f;
    const float left = right - labelSize.x - digitsWidth - 34.0f;
    auto& draw = *ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
    draw.AddRectFilled({left, top}, {right, top + height}, INK, 3.0f);
    draw.AddRectFilled({left, top + 5.0f}, {left + 3.0f, top + height - 5.0f}, PLAYER);
    draw.AddText({left + 12.0f, top + (height - labelSize.y) * 0.5f}, IM_COL32_WHITE, "残り人数");
    const float width = ImGui::GetFont()->CalcTextSizeA(numberSize, FLT_MAX, 0.0f, number).x;
    draw.AddText(ImGui::GetFont(), numberSize, {right - 10.0f - width, top + 6.0f}, PLAYER, number);
}

/** @brief 北を上に固定した地図を描き、小地図は自分を追従し、全体図は戦場全体を収めます。 */
void BattleRoyaleMap::Draw(const MatchStatus& _status, const PlayerStateSnapshot& _player,
    const SceneCamera& _camera, const ImGuiViewport& _viewport, bool _expanded, float _topInset,
    std::span<const ImVec2> _teammates) const
{
    const bool battleRoyale = _status.mode == 5;
    const ImVec2 size(_viewport.WorkSize.x, _viewport.WorkSize.y - _topInset);
    const ImVec2 pos(_viewport.WorkPos.x, _viewport.WorkPos.y + _topInset);
    const float margin = 16.0f;
    const float available = (std::min)(size.x, size.y) - margin * 2.0f;
    if (available < 100.0f) return;
    const float side = std::floor((std::min)(available, _expanded
        ? 548.0f : 188.0f));
    const ImVec2 origin = _expanded
        ? ImVec2(std::floor(pos.x + (size.x - side) * 0.5f), std::floor(pos.y + (size.y - side) * 0.5f))
        : ImVec2(pos.x + margin, pos.y + margin);
    const ImVec2 end(origin.x + side, origin.y + side);
    const float half = side * 0.5f;
    const float worldExtent = battleRoyale ? MAP_HALF_EXTENT : m_mapHalfExtent;
    const float scale = half / (_expanded ? worldExtent : (std::min)(worldExtent, 100.0f));
    const float focusX = _expanded ? (battleRoyale ? 0.0f : m_mapCenter.x) : _player.m_position.x;
    const float focusZ = _expanded ? (battleRoyale ? 0.0f : m_mapCenter.y) : _player.m_position.z;
    const auto project = [&](float x, float z) {
        return ImVec2(origin.x + half + (x - focusX) * scale, origin.y + half - (z - focusZ) * scale);
    };
    auto& draw = *ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
    draw.PushClipRect(origin, end, true);
    draw.AddRectFilled(origin, end, INK);
    for (const auto& item : m_terrain)
    {
        const auto lo = project(item.minXZ.x, item.maxXZ.y);
        const auto hi = project(item.maxXZ.x, item.minXZ.y);
        if (hi.x > origin.x && hi.y > origin.y && lo.x < end.x && lo.y < end.y)
            draw.AddRectFilled(lo, hi, item.color);
    }
    for (int m = -400; m <= 400; m += 100)
    {
        draw.AddLine(project(static_cast<float>(m), MAP_HALF_EXTENT), project(static_cast<float>(m), -MAP_HALF_EXTENT), IM_COL32(174, 203, 196, 35));
        draw.AddLine(project(-MAP_HALF_EXTENT, static_cast<float>(m)), project(MAP_HALF_EXTENT, static_cast<float>(m)), IM_COL32(174, 203, 196, 35));
    }
    const auto& worldCenter = _status.ringCenterMeters;
    const auto ringCenter = project(worldCenter[0], worldCenter[2]);
    const float radius = _status.radiusDecimeters * 0.1f;
    const float radiusPx = radius * scale;
    const float dx = half + std::abs(focusX - worldCenter[0]) * scale;
    const float dy = half + std::abs(focusZ - worldCenter[2]) * scale;
    if (battleRoyale && std::hypot(dx, dy) > radiusPx)
    {
        // 視野の中心が移動しても、危険領域の外周が地図の四隅まで届くようにします。
        ShadeOutside(draw, ringCenter, (std::max)({dx, dy, radiusPx}), radiusPx);
        if (radiusPx > 0.0f)
        {
            draw.AddCircle(ringCenter, radiusPx, INK, SEGMENTS, _expanded ? 9.0f : 7.0f);
            draw.AddCircle(ringCenter, radiusPx, RING, SEGMENTS, _expanded ? 5.0f : 4.0f);
            draw.AddCircle(ringCenter, radiusPx, IM_COL32_WHITE, SEGMENTS, 1.0f);
        }
    }
    for (const auto& teammate : _teammates)
        draw.AddCircleFilled(project(teammate.x, teammate.y), _expanded ? 4.0f : 3.0f, IM_COL32(80, 200, 255, 255));
    const auto here = project(_player.m_position.x, _player.m_position.z);
    const float distance = std::hypot(_player.m_position.x - worldCenter[0], _player.m_position.z - worldCenter[2]);
    const float outside = distance - radius;
    if (battleRoyale && radius > 0.0f && outside > 0.0f)
    {
        // 円の中心へ向かう線分上で最も近い安全圏を示します。
        const float edge = (std::max)(0.0f, radius - 2.0f) / distance;
        const auto safe = project(worldCenter[0] + (_player.m_position.x - worldCenter[0]) * edge,
            worldCenter[2] + (_player.m_position.z - worldCenter[2]) * edge);
        draw.AddLine(here, safe, INK, 6.0f);
        draw.AddLine(here, safe, RING, 3.0f);
        draw.AddCircleFilled(safe, 5.0f, IM_COL32_WHITE);
        draw.AddCircle(safe, 7.0f, INK, 24, 2.0f);
    }
    const auto forward = _camera.GetHorizontalForward();
    const float marker = _expanded ? 10.0f : 7.0f;
    const ImVec2 tip(here.x + marker * forward.x, here.y - marker * forward.z);
    const ImVec2 base(here.x - marker * 0.55f * forward.x, here.y + marker * 0.55f * forward.z);
    const ImVec2 left(base.x - marker * 0.60f * forward.z, base.y - marker * 0.60f * forward.x);
    const ImVec2 right(base.x + marker * 0.60f * forward.z, base.y + marker * 0.60f * forward.x);
    draw.AddCircleFilled(here, marker + 2.0f, INK);
    draw.AddTriangleFilled(tip, right, left, battleRoyale ? PLAYER : IM_COL32(80, 200, 255, 255));

    const auto badge = [&](ImVec2 at, const char* label, ImU32 color) {
        const auto textSize = ImGui::CalcTextSize(label);
        draw.AddRectFilled(at, {at.x + textSize.x + 10.0f, at.y + textSize.y + 4.0f}, INK, 2.0f);
        draw.AddText({at.x + 5.0f, at.y + 2.0f}, color, label);
    };
    badge({origin.x + 5.0f, origin.y + 5.0f}, "N", IM_COL32_WHITE);
    const char* hint = _expanded ? "M  閉じる" : "M  全体図";
    badge({end.x - ImGui::CalcTextSize(hint).x - 15.0f, origin.y + 5.0f}, hint, IM_COL32_WHITE);
    char status[80]{};
    if (!battleRoyale) std::snprintf(status, sizeof(status), "%s", _status.mode == 0 ? "現在地" : "自分・味方");
    else if (radius <= 0.0f) std::snprintf(status, sizeof(status), "安置消滅");
    else if (outside > 0.0f) std::snprintf(status, sizeof(status), "安置まで %.0f m", std::ceil(outside));
    else if (_expanded) std::snprintf(status, sizeof(status), "安置内  /  半径 %.0f m", radius);
    else std::snprintf(status, sizeof(status), "安置内");
    const float footer = end.y - ImGui::GetTextLineHeight() - 9.0f;
    badge({origin.x + 5.0f, footer}, status, battleRoyale && (radius <= 0.0f || outside > 0.0f) ? IM_COL32(255, 167, 144, 255) : RING);
    if (_expanded)
    {
        const float rulerMeters = worldExtent < 100.0f ? 10.0f : 100.0f;
        const ImVec2 bar(end.x - 12.0f - rulerMeters * scale, end.y - 8.0f);
        draw.AddLine(bar, {end.x - 12.0f, bar.y}, IM_COL32_WHITE, 2.0f);
        draw.AddText({bar.x, bar.y - ImGui::GetTextLineHeight()}, IM_COL32_WHITE, rulerMeters == 10.0f ? "10 m" : "100 m");
    }
    draw.PopClipRect();
    draw.AddRect(origin, end, IM_COL32(159, 178, 154, 230), 0.0f, 0, 2.0f);
    if (_expanded)
    {
        const auto titleSize = ImGui::CalcTextSize(m_mapName.c_str());
        // 全体図の見出しを枠内へ収め、画面上部のタイマーと重ならないようにします。
        badge({origin.x + (side - titleSize.x - 10.0f) * 0.5f, origin.y + 5.0f},
            m_mapName.c_str(), IM_COL32_WHITE);
    }
    if (battleRoyale && radius > 0.0f && outside > 0.0f)
        DrawReturnDirection(draw, _camera, _viewport,
            {worldCenter[0] - _player.m_position.x, worldCenter[2] - _player.m_position.z}, outside);
}

/** @brief 床から上空まで続く円周を戦場に描画し、遮蔽物の深度と通常のカメラを使います。 */
void BattleRoyaleMap::DrawWorldBoundary(const MatchStatus& _status)
{
    const float radius = _status.radiusDecimeters * 0.1f;
    if (radius <= 0.0f) return;
    const auto& center = _status.ringCenterMeters;
    // 半透明の壁は深度を読み、背後の地形や他の描画を隠す深度を書き込みません。
    DirectX::XMFLOAT4X4 world;
    DirectX::XMStoreFloat4x4(&world, DirectX::XMMatrixTranspose(
        DirectX::XMMatrixScaling(radius, 32.0f, radius) *
        DirectX::XMMatrixTranslation(center[0], center[1] - 8.0f, center[2])));
    Geometory::SetWorld(world);
    Geometory::SetColor({.12f, .85f, 1.0f, 1.0f});
    Geometory::EnableLight(false);
    SetBlendMode(BLEND_ALPHA);
    SetDepthTest(DEPTH_ENABLE_TEST);
    Geometory::DrawRingWall();
    SetBlendMode(BLEND_NONE);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
    DirectX::XMStoreFloat4x4(&world, DirectX::XMMatrixIdentity());
    Geometory::SetWorld(world);
    Geometory::SetColor({1, 1, 1, 1});
    Geometory::EnableLight(true);
    constexpr DirectX::XMFLOAT4 bright{0.35f, 1.0f, 1.0f, 1.0f};
    constexpr DirectX::XMFLOAT4 dim{0.12f, 0.75f, 0.95f, 1.0f};
    const auto& unit = CirclePoints();
    for (int i = 0; i < SEGMENTS; ++i)
    {
        const auto point = [&](int index, float height) {
            return DirectX::XMFLOAT3{center[0] + radius * unit[index].x, center[1] + height, center[2] + radius * unit[index].y};
        };
        for (float height : {0.18f, 0.35f, 2.4f, 8.0f, 16.0f, 24.0f})
            Geometory::AddLine(point(i, height), bright, point(i + 1, height), bright);
        if (i % 2 == 0)
            Geometory::AddLine(point(i, -8.0f), bright, point(i, 24.0f), dim);
    }
    Geometory::DrawLines();
}

