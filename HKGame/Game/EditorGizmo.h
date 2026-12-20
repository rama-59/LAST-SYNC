#pragma once

#include <array>

#include "03-Math/Vector.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

/** @brief ギズモが変更する値の種別です。 */
enum class GIZMO_MODE
{
    TRANSLATE,
    ROTATE,
    SCALE,
};
/** @brief ギズモの座標用途です。 */
enum class GIZMO_SPACE
{
    SCREEN_2D,
    WORLD_3D,
};

/** @brief マウス位置に一致したハンドル番号です。 */
struct GizmoHandleHit { int m_handleId = -1; };

/** @brief ギズモ描画と当たり判定に必要なスクリーン座標です。 */
struct GizmoDrawDesc
{
    static constexpr std::size_t ROTATION_RING_POINT_COUNT = 48;

    GIZMO_SPACE m_space = GIZMO_SPACE::SCREEN_2D;
    GIZMO_MODE m_mode = GIZMO_MODE::TRANSLATE;
    ImVec2 m_centerScreen{};
    ImVec2 m_axisScreen[3]{};
    std::array<std::array<ImVec2, ROTATION_RING_POINT_COUNT>, 3> m_rotationRings{};
    std::array<std::array<bool, ROTATION_RING_POINT_COUNT>, 3> m_ringPointFront{};
    std::array<std::array<Vector3, ROTATION_RING_POINT_COUNT>, 3> m_worldRingPoints{};
    std::array<ImVec2, ROTATION_RING_POINT_COUNT> m_viewRing{};
    std::array<Vector3, ROTATION_RING_POINT_COUNT> m_viewRingWorldPoints{};
    ImVec2 m_planeQuads[3][4]{};
    ImVec2 m_corners[4]{};
    float m_handlePixelLength = 72.0f;
    bool m_axisEnabled[3]{ true, true, true };
    bool m_ringEnabled[3]{ true, true, true };
    bool m_hasRotationRings = false;
    bool m_hasRingPointFront = false;
    bool m_hasViewRing = false;
    bool m_planeEnabled[3]{};
    int m_hoveredHandle = -1;
};

/** @brief UIとマップで共有するスクリーン空間ギズモです。 */
class EditorGizmo final
{
public:
    /** @brief マウス状態を更新し現在のハンドルを返します。 */
    GizmoHandleHit Update(const GizmoDrawDesc& _desc, ImVec2 _mouse, bool _isLmbDown, bool _isLmbPressed, bool _isLmbReleased);
    /** @brief フォアグラウンドへギズモを描画します。 */
    void Draw(const GizmoDrawDesc& _desc) const;
    /** @brief ドラッグ中かを確認します。 */
    bool IsDragging() const;
    /** @brief 前フレームからのマウス差分を取得します。 */
    ImVec2 DragDeltaScreen() const;
    /** @brief ドラッグ開始からのマウス累積差分を取得します。 */
    ImVec2 DragTotalScreen() const;
    /** @brief ライフサイクル中断時にドラッグ状態を取り消します。 */
    void CancelDrag();
    /** @brief このフレームにギズモが左ドラッグを消費したか確認します。 */
    bool ConsumedDragThisFrame() const;
    /** @brief マウス位置にあるハンドルを副作用なしで取得します。 */
    static GizmoHandleHit HitTest(const GizmoDrawDesc& _desc, ImVec2 _mouse);

private:
    int m_draggingHandle = -1;
    ImVec2 m_previousMouse{};
    ImVec2 m_dragStartMouse{};
    ImVec2 m_dragDelta{};
    bool m_consumedDragThisFrame = false;
};

