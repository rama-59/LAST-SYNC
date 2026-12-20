#include "EditorGizmo.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace
{
    constexpr float HANDLE_HALF_SIZE = 10.0f;
    constexpr float LINE_HIT_DISTANCE = 10.0f;
    constexpr float ROTATION_RING_HIT_DISTANCE = 8.0f;
    constexpr float ROTATION_HANDLE_DISTANCE = 38.0f;

    /** @brief 2次元ベクトルの長さを取得します。 */
    float Length(ImVec2 _value) { return std::sqrt(_value.x * _value.x + _value.y * _value.y); }
    /** @brief 2点の中点を取得します。 */
    ImVec2 Midpoint(ImVec2 _first, ImVec2 _second) { return ImVec2((_first.x + _second.x) * 0.5f, (_first.y + _second.y) * 0.5f); }
    /** @brief 指定方向を正規化します。 */
    ImVec2 Normalize(ImVec2 _value)
    {
        const float length = Length(_value);
        if (length > 0.0001f)
        {
            return ImVec2(_value.x / length, _value.y / length);
        }
        // 長さがほぼゼロなら、除算せず方向なしとして扱います。
        return ImVec2{};
    }
    /** @brief 点が正方形ハンドル内にあるか確認します。 */
    bool IsInsideHandle(ImVec2 _point, ImVec2 _center)
    {
        return std::abs(_point.x - _center.x) <= HANDLE_HALF_SIZE && std::abs(_point.y - _center.y) <= HANDLE_HALF_SIZE;
    }
    /** @brief 点と線分の最短距離を取得します。 */
    float DistanceToSegment(ImVec2 _point, ImVec2 _first, ImVec2 _second)
    {
        const ImVec2 segment(_second.x - _first.x, _second.y - _first.y);
        const float squaredLength = segment.x * segment.x + segment.y * segment.y;
        if (squaredLength <= 0.0001f)
        {
            return Length(ImVec2(_point.x - _first.x, _point.y - _first.y));
        }
        const float ratio = std::clamp(((_point.x - _first.x) * segment.x + (_point.y - _first.y) * segment.y) / squaredLength, 0.0f, 1.0f);
        return Length(ImVec2(_point.x - (_first.x + segment.x * ratio), _point.y - (_first.y + segment.y * ratio)));
    }
    /** @brief 点が凸四角形の内側にあるか確認します。 */
    bool IsInsideQuad(ImVec2 _point, const ImVec2 _corners[4])
    {
        float previousCross = 0.0f;
        for (int index = 0; index < 4; ++index)
        {
            const ImVec2 first = _corners[index];
            const ImVec2 second = _corners[(index + 1) % 4];
            const float cross = (second.x - first.x) * (_point.y - first.y) - (second.y - first.y) * (_point.x - first.x);
            if (std::abs(cross) <= 0.0001f)
            {
                continue;
            }
            if (previousCross != 0.0f && (cross > 0.0f) != (previousCross > 0.0f))
            {
                return false;
            }
            previousCross = cross;
        }
        return true;
    }
    /** @brief UI用8ハンドルの座標を生成します。 */
    std::array<ImVec2, 8> MakeUiHandles(const GizmoDrawDesc& _desc)
    {
        return { _desc.m_corners[0], Midpoint(_desc.m_corners[0], _desc.m_corners[1]), _desc.m_corners[1],
            Midpoint(_desc.m_corners[1], _desc.m_corners[2]), _desc.m_corners[2], Midpoint(_desc.m_corners[2], _desc.m_corners[3]),
            _desc.m_corners[3], Midpoint(_desc.m_corners[3], _desc.m_corners[0]) };
    }
    /** @brief UI回転ハンドルの座標を生成します。 */
    ImVec2 MakeRotationHandle(const GizmoDrawDesc& _desc)
    {
        const ImVec2 top = Midpoint(_desc.m_corners[0], _desc.m_corners[1]);
        ImVec2 outward = Normalize(ImVec2(top.x - _desc.m_centerScreen.x, top.y - _desc.m_centerScreen.y));
        if (Length(outward) <= 0.0001f)
        {
            outward = ImVec2(0.0f, -1.0f);
        }
        return ImVec2(top.x + outward.x * ROTATION_HANDLE_DISTANCE, top.y + outward.y * ROTATION_HANDLE_DISTANCE);
    }
    /** @brief 指定ハンドルがホバーまたはドラッグ中か確認します。 */
    bool IsHighlighted(const GizmoDrawDesc& _desc, int _draggingHandle, int _handleId)
    {
        // ドラッグ中は、マウス直下よりも操作中のハンドルを優先します。
        if (_draggingHandle >= 0)
        {
            return _draggingHandle == _handleId;
        }
        return _desc.m_hoveredHandle == _handleId;
    }
    /** @brief ドラッグ中の他ハンドルを薄くする色を取得します。 */
    ImU32 MakeHandleColor(ImU32 _baseColor, bool _isHighlighted, bool _isDragging)
    {
        if (_isHighlighted)
        {
            return IM_COL32(255, 220, 40, 255);
        }
        if (!_isDragging)
        {
            return _baseColor;
        }
        const ImVec4 color = ImGui::ColorConvertU32ToFloat4(_baseColor);
        return ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, color.w * 0.3f));
    }
    /** @brief リング線分が手前側として有効か確認します。 */
    bool IsFrontRingSegment(const GizmoDrawDesc& _desc, int _axis, std::size_t _pointIndex)
    {
        if (!_desc.m_hasRingPointFront)
        {
            return true;
        }
        const std::size_t nextIndex = (_pointIndex + 1) % GizmoDrawDesc::ROTATION_RING_POINT_COUNT;
        return _desc.m_ringPointFront[_axis][_pointIndex] && _desc.m_ringPointFront[_axis][nextIndex];
    }
}

/** @brief マウス位置にあるハンドルを副作用なしで取得します。 */
GizmoHandleHit EditorGizmo::HitTest(const GizmoDrawDesc& _desc, ImVec2 _mouse)
{
    if (_desc.m_space == GIZMO_SPACE::SCREEN_2D)
    {
        const auto handles = MakeUiHandles(_desc);
        for (int index = 0; index < static_cast<int>(handles.size()); ++index)
        {
            if (IsInsideHandle(_mouse, handles[static_cast<std::size_t>(index)]))
            {
                return { index };
            }
        }
        if (Length(ImVec2(_mouse.x - MakeRotationHandle(_desc).x, _mouse.y - MakeRotationHandle(_desc).y)) <= HANDLE_HALF_SIZE + 2.0f)
        {
            return { 8 };
        }
        if (IsInsideQuad(_mouse, _desc.m_corners))
        {
            return { 9 };
        }
        return {};
    }

    if (_desc.m_mode == GIZMO_MODE::ROTATE)
    {
        int nearestHandle = -1;
        float nearestDistance = ROTATION_RING_HIT_DISTANCE;
        if (_desc.m_hasRotationRings)
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                if (!_desc.m_ringEnabled[axis])
                {
                    continue;
                }
                const auto& ring = _desc.m_rotationRings[axis];
                for (std::size_t pointIndex = 0; pointIndex < ring.size(); ++pointIndex)
                {
                    if (!IsFrontRingSegment(_desc, axis, pointIndex))
                    {
                        continue;
                    }
                    const ImVec2 first = ring[pointIndex];
                    const ImVec2 second = ring[(pointIndex + 1) % ring.size()];
                    const float distance = DistanceToSegment(_mouse, first, second);
                    if (distance <= nearestDistance)
                    {
                        nearestDistance = distance;
                        nearestHandle = 10 + axis;
                    }
                }
            }
        }
        if (_desc.m_hasViewRing)
        {
            for (std::size_t pointIndex = 0; pointIndex < _desc.m_viewRing.size(); ++pointIndex)
            {
                const ImVec2 first = _desc.m_viewRing[pointIndex];
                const ImVec2 second = _desc.m_viewRing[(pointIndex + 1) % _desc.m_viewRing.size()];
                const float distance = DistanceToSegment(_mouse, first, second);
                if (distance <= nearestDistance)
                {
                    nearestDistance = distance;
                    nearestHandle = 14;
                }
            }
        }
        return { nearestHandle };
    }
    if (_desc.m_mode == GIZMO_MODE::TRANSLATE)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            if (_desc.m_planeEnabled[axis] && IsInsideQuad(_mouse, _desc.m_planeQuads[axis]))
            {
                return { 15 + axis };
            }
        }
    }
    if (_desc.m_mode == GIZMO_MODE::SCALE && IsInsideHandle(_mouse, _desc.m_centerScreen))
    {
        return { 13 };
    }
    int nearestHandle = -1;
    float nearestDistance = LINE_HIT_DISTANCE;
    for (int axis = 0; axis < 3; ++axis)
    {
        if (!_desc.m_axisEnabled[axis])
        {
            continue;
        }
        const ImVec2 direction = Normalize(_desc.m_axisScreen[axis]);
        if (Length(direction) <= 0.0001f)
        {
            continue;
        }
        const ImVec2 end(_desc.m_centerScreen.x + direction.x * _desc.m_handlePixelLength, _desc.m_centerScreen.y + direction.y * _desc.m_handlePixelLength);
        const float distance = DistanceToSegment(_mouse, _desc.m_centerScreen, end);
        if (distance <= nearestDistance)
        {
            nearestDistance = distance;
            nearestHandle = 10 + axis;
        }
    }
    return { nearestHandle };
}

/** @brief マウス状態を更新し現在のハンドルを返します。 */
GizmoHandleHit EditorGizmo::Update(const GizmoDrawDesc& _desc, ImVec2 _mouse, bool _isLmbDown, bool _isLmbPressed, bool _isLmbReleased)
{
    m_dragDelta = {};
    m_consumedDragThisFrame = false;
    if (m_draggingHandle >= 0)
    {
        m_dragDelta = ImVec2(_mouse.x - m_previousMouse.x, _mouse.y - m_previousMouse.y);
        m_previousMouse = _mouse;
        m_consumedDragThisFrame = _isLmbDown || _isLmbReleased;
        const int handle = m_draggingHandle;
        if (_isLmbReleased || !_isLmbDown)
        {
            m_draggingHandle = -1;
        }
        return { handle };
    }
    const GizmoHandleHit hit = HitTest(_desc, _mouse);
    if (_isLmbPressed && hit.m_handleId >= 0)
    {
        m_draggingHandle = hit.m_handleId;
        m_previousMouse = _mouse;
        m_dragStartMouse = _mouse;
        m_consumedDragThisFrame = true;
    }
    return hit;
}

/** @brief フォアグラウンドへギズモを描画します。 */
void EditorGizmo::Draw(const GizmoDrawDesc& _desc) const
{
    ImDrawList* drawList = ImGui::GetForegroundDrawList();
    if (drawList == nullptr)
    {
        return;
    }
    if (_desc.m_space == GIZMO_SPACE::SCREEN_2D)
    {
        drawList->AddQuadFilled(
            _desc.m_corners[0], _desc.m_corners[1], _desc.m_corners[2], _desc.m_corners[3],
            IM_COL32(255, 220, 40, 24));
        for (int index = 0; index < 4; ++index)
        {
            drawList->AddLine(_desc.m_corners[index], _desc.m_corners[(index + 1) % 4], IM_COL32(255, 220, 40, 255), 2.0f);
        }
        for (const ImVec2 handle : MakeUiHandles(_desc))
        {
            drawList->AddRectFilled(ImVec2(handle.x - HANDLE_HALF_SIZE, handle.y - HANDLE_HALF_SIZE), ImVec2(handle.x + HANDLE_HALF_SIZE, handle.y + HANDLE_HALF_SIZE), IM_COL32(255, 220, 40, 255));
        }
        const ImVec2 rotation = MakeRotationHandle(_desc);
        const ImVec2 top = Midpoint(_desc.m_corners[0], _desc.m_corners[1]);
        drawList->AddLine(top, rotation, IM_COL32(255, 220, 40, 255), 2.0f);
        drawList->AddCircleFilled(rotation, HANDLE_HALF_SIZE, IM_COL32(255, 140, 40, 255));
        drawList->AddCircleFilled(_desc.m_centerScreen, 4.0f, IM_COL32(255, 70, 70, 255));
        return;
    }

    constexpr ImU32 COLORS[3]{ IM_COL32(245, 70, 70, 255), IM_COL32(70, 230, 90, 255), IM_COL32(70, 140, 255, 255) };
    if (_desc.m_mode == GIZMO_MODE::ROTATE)
    {
        if (_desc.m_hasRotationRings)
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                if (!_desc.m_ringEnabled[axis])
                {
                    continue;
                }
                const auto& ring = _desc.m_rotationRings[axis];
                const int handleId = 10 + axis;
                const bool isHighlighted = IsHighlighted(_desc, m_draggingHandle, handleId);
                const ImU32 frontColor = MakeHandleColor(COLORS[axis], isHighlighted, IsDragging());
                const ImVec4 baseColor = ImGui::ColorConvertU32ToFloat4(COLORS[axis]);
                float backAlpha = 0.15f;
                if (!isHighlighted && IsDragging())
                {
                    backAlpha = 0.15f * 0.3f;
                }
                const ImU32 backColor = ImGui::ColorConvertFloat4ToU32(ImVec4(baseColor.x, baseColor.y, baseColor.z, baseColor.w * backAlpha));
                float thickness = 2.5f;
                if (isHighlighted)
                {
                    thickness = 4.0f;
                }
                for (std::size_t pointIndex = 0; pointIndex < ring.size(); ++pointIndex)
                {
                    const ImVec2 first = ring[pointIndex];
                    const ImVec2 second = ring[(pointIndex + 1) % ring.size()];
                    ImU32 segmentColor = backColor;
                    if (IsFrontRingSegment(_desc, axis, pointIndex))
                    {
                        segmentColor = frontColor;
                    }
                    drawList->AddLine(first, second, segmentColor, thickness);
                }
            }
        }
        if (_desc.m_hasViewRing)
        {
            const ImU32 color = MakeHandleColor(IM_COL32_WHITE, IsHighlighted(_desc, m_draggingHandle, 14), IsDragging());
            float thickness = 2.5f;
            if (IsHighlighted(_desc, m_draggingHandle, 14))
            {
                thickness = 4.0f;
            }
            drawList->AddPolyline(_desc.m_viewRing.data(), static_cast<int>(_desc.m_viewRing.size()), color, ImDrawFlags_Closed, thickness);
        }
        return;
    }
    if (_desc.m_mode == GIZMO_MODE::TRANSLATE)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            if (!_desc.m_planeEnabled[axis])
            {
                continue;
            }
            const int handleId = 15 + axis;
            const ImU32 color = MakeHandleColor(COLORS[axis], IsHighlighted(_desc, m_draggingHandle, handleId), IsDragging());
            const ImVec4 colorFloat = ImGui::ColorConvertU32ToFloat4(color);
            const ImU32 fillColor = ImGui::ColorConvertFloat4ToU32(ImVec4(colorFloat.x, colorFloat.y, colorFloat.z, colorFloat.w * 0.3f));
            drawList->AddQuadFilled(_desc.m_planeQuads[axis][0], _desc.m_planeQuads[axis][1], _desc.m_planeQuads[axis][2], _desc.m_planeQuads[axis][3], fillColor);
            float thickness = 1.5f;
            if (IsHighlighted(_desc, m_draggingHandle, handleId))
            {
                thickness = 3.0f;
            }
            drawList->AddPolyline(_desc.m_planeQuads[axis], 4, color, ImDrawFlags_Closed, thickness);
        }
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        if (!_desc.m_axisEnabled[axis])
        {
            continue;
        }
        const ImVec2 direction = Normalize(_desc.m_axisScreen[axis]);
        if (Length(direction) <= 0.0001f)
        {
            continue;
        }
        const ImVec2 end(_desc.m_centerScreen.x + direction.x * _desc.m_handlePixelLength, _desc.m_centerScreen.y + direction.y * _desc.m_handlePixelLength);
        const int handleId = 10 + axis;
        const ImU32 color = MakeHandleColor(COLORS[axis], IsHighlighted(_desc, m_draggingHandle, handleId), IsDragging());
        float thickness = 3.0f;
        if (IsHighlighted(_desc, m_draggingHandle, handleId))
        {
            thickness = 4.0f;
        }
        drawList->AddLine(_desc.m_centerScreen, end, color, thickness);
        if (_desc.m_mode == GIZMO_MODE::SCALE)
        {
            drawList->AddRectFilled(ImVec2(end.x - 5.0f, end.y - 5.0f), ImVec2(end.x + 5.0f, end.y + 5.0f), color);
        }
        else
        {
            drawList->AddTriangleFilled(end, ImVec2(end.x - direction.x * 13.0f - direction.y * 5.0f, end.y - direction.y * 13.0f + direction.x * 5.0f), ImVec2(end.x - direction.x * 13.0f + direction.y * 5.0f, end.y - direction.y * 13.0f - direction.x * 5.0f), color);
        }
    }
    if (_desc.m_mode == GIZMO_MODE::SCALE)
    {
        const ImU32 color = MakeHandleColor(IM_COL32_WHITE, IsHighlighted(_desc, m_draggingHandle, 13), IsDragging());
        drawList->AddRectFilled(ImVec2(_desc.m_centerScreen.x - 6.0f, _desc.m_centerScreen.y - 6.0f), ImVec2(_desc.m_centerScreen.x + 6.0f, _desc.m_centerScreen.y + 6.0f), color);
    }
}

/** @brief ドラッグ中かを確認します。 */
bool EditorGizmo::IsDragging() const { return m_draggingHandle >= 0; }
/** @brief 前フレームからのマウス差分を取得します。 */
ImVec2 EditorGizmo::DragDeltaScreen() const { return m_dragDelta; }
/** @brief ドラッグ開始からのマウス累積差分を取得します。 */
ImVec2 EditorGizmo::DragTotalScreen() const { return ImVec2(m_previousMouse.x - m_dragStartMouse.x, m_previousMouse.y - m_dragStartMouse.y); }
/** @brief ライフサイクル中断時にドラッグ状態を取り消します。 */
void EditorGizmo::CancelDrag()
{
    m_draggingHandle = -1;
    m_previousMouse = {};
    m_dragStartMouse = {};
    m_dragDelta = {};
    m_consumedDragThisFrame = false;
}
/** @brief このフレームにギズモが左ドラッグを消費したか確認します。 */
bool EditorGizmo::ConsumedDragThisFrame() const { return m_consumedDragThisFrame; }

