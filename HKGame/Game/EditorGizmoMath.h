#pragma once

#include <DirectXMath.h>

#include "EditorGizmo.h"
#include "EditorLocalOffsetGizmo.h"
#include "EditorPick.h"

/** @brief World3Dギズモの描画値を生成するための入力です。 */
struct WorldGizmoFrame
{
    Vector3 m_center{};
    GizmoAxisBasis m_basis{};
    GIZMO_MODE m_mode = GIZMO_MODE::TRANSLATE;
    float m_rotationRadiusPixels = 64.0f;
};

/** @brief World3Dギズモのドラッグ開始時に固定する値です。 */
struct WorldGizmoDragState
{
    WorldGizmoFrame m_frame{};
    Vector3 m_axis{};
    Vector3 m_viewDirection{};
    ImVec2 m_startMouse{};
    ImVec2 m_ringTangent{};
    float m_ringRadiusPixels = 64.0f;
    float m_startAxisDistance = 0.0f;
    Vector3 m_startPlaneOffset{};
    bool m_hasAxisDistance = false;
    bool m_hasPlaneOffset = false;
    bool m_hasRingTangent = false;
    bool m_isValid = false;
};

/**
 * @brief 回転リング上の掴んだ点における画面上の接線方向を求めます。
 * @param[in] _center ギズモ中心のワールド座標です。
 * @param[in] _axis 回転軸のワールド方向です。正規化済みとします。
 * @param[in] _grabWorldPoint リング上で掴んだ点のワールド座標です。
 * @param[in] _view 非転置のView行列です。
 * @param[in] _projection 非転置のProjection行列です。
 * @param[in] _screenSize クライアント領域のサイズです。
 * @param[out] _outTangent 正の回転で掴んだ点が動く画面方向です。
 * @return 接線が画面上で十分な長さを持つ場合はtrueを返します。
 */
bool ComputeRingScreenTangent(const Vector3& _center, const Vector3& _axis, const Vector3& _grabWorldPoint, const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, ImVec2 _screenSize, ImVec2& _outTangent);

/**
 * @brief 接線方向へのマウス移動量から回転角を求めます。
 * @param[in] _tangent ComputeRingScreenTangentで求めた画面接線です。
 * @param[in] _dragDelta ドラッグ開始からのマウス累積移動量です。
 * @param[in] _ringRadiusPixels リングの画面上の半径です。
 * @return 回転角（度）です。
 */
float ComputeRingDragAngleDegrees(ImVec2 _tangent, ImVec2 _dragDelta, float _ringRadiusPixels);

/**
 * @brief マウスレイと軸を含む平面の交点から、軸方向の移動量を求めます。
 * @param[in] _ray マウス位置のワールドレイです。
 * @param[in] _origin ドラッグ開始時のギズモ中心です。
 * @param[in] _axis 移動軸のワールド方向です。正規化済みとします。
 * @param[in] _viewDirection カメラの視線方向です。
 * @param[out] _outDistance 軸に沿った符号付き距離です。
 * @return 平面と交差した場合はtrueを返します。
 */
bool ComputeAxisDragDistance(const EditorRay& _ray, const Vector3& _origin, const Vector3& _axis, const Vector3& _viewDirection, float& _outDistance);

/**
 * @brief マウスレイと平面の交点から、平面内の移動量を求めます。
 * @param[in] _ray マウス位置のワールドレイです。
 * @param[in] _origin ドラッグ開始時のギズモ中心です。
 * @param[in] _planeNormal 平面の正規化済み法線です。
 * @param[out] _outOffset 交点からoriginを引いたワールドベクトルです。
 * @return 平面と交差した場合はtrueを返します。
 */
bool ComputePlaneDragOffset(const EditorRay& _ray, const Vector3& _origin, const Vector3& _planeNormal, Vector3& _outOffset);

/**
 * @brief ドラッグ量をスナップ刻みへ丸めます。
 * @param[in] _amount ドラッグ開始からの累積量です。
 * @param[in] _step 刻み幅です。0以下のときは丸めません。
 * @return 丸めた量です。
 */
float SnapDragAmount(float _amount, float _step);

/**
 * @brief World3Dギズモの描画値を生成します。
 * @param[in] _frame ギズモ中心・軸・モードです。
 * @param[in] _view 非転置のView行列です。
 * @param[in] _projection 非転置のProjection行列です。
 * @param[in] _screenSize クライアント領域のサイズです。
 * @param[in] _viewportOffset ImGuiビューポートのオフセットです。
 * @param[out] _outDesc 描画とヒット判定に使用する値です。
 * @return 中心を投影できた場合はtrueを返します。
 */
bool BuildWorldGizmoDesc(const WorldGizmoFrame& _frame, const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, ImVec2 _screenSize, ImVec2 _viewportOffset, GizmoDrawDesc& _outDesc);

/**
 * @brief World3Dギズモのドラッグ開始値を固定します。
 * @param[in] _frame ドラッグ対象のギズモ枠です。
 * @param[in] _desc 投影済みの描画値です。
 * @param[in] _view 非転置のView行列です。
 * @param[in] _projection 非転置のProjection行列です。
 * @param[in] _screenSize クライアント領域のサイズです。
 * @param[in] _viewportOffset ImGuiビューポートのオフセットです。
 * @param[in] _mouse ドラッグ開始時のスクリーン座標です。
 * @param[in] _startRay ドラッグ開始時のマウスレイです。
 * @param[in] _viewDirection カメラの視線方向です。
 * @param[in] _handleId 掴んだハンドル番号です。
 * @param[out] _outState 固定したドラッグ状態です。
 * @return 必要な開始値を取得できた場合はtrueを返します。
 */
bool BeginWorldGizmoDrag(const WorldGizmoFrame& _frame, const GizmoDrawDesc& _desc, const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, ImVec2 _screenSize, ImVec2 _viewportOffset, ImVec2 _mouse, const EditorRay& _startRay, const Vector3& _viewDirection, int _handleId, WorldGizmoDragState& _outState);

/**
 * @brief 軸ドラッグの開始時からの累積移動量を求めます。
 * @param[in] _state ドラッグ開始時に固定した状態です。
 * @param[in] _currentRay 現在のマウスレイです。
 * @param[out] _outAmount 軸方向の累積移動量です。
 * @return 移動量を求められた場合はtrueを返します。
 */
bool ComputeWorldGizmoAxisAmount(const WorldGizmoDragState& _state, const EditorRay& _currentRay, float& _outAmount);

/**
 * @brief 平面ドラッグの開始時からの累積移動量を求めます。
 * @param[in] _state ドラッグ開始時に固定した状態です。
 * @param[in] _currentRay 現在のマウスレイです。
 * @param[out] _outOffset 平面内のワールド累積移動量です。
 * @return 移動量を求められた場合はtrueを返します。
 */
bool ComputeWorldGizmoPlaneOffset(const WorldGizmoDragState& _state, const EditorRay& _currentRay, Vector3& _outOffset);

/**
 * @brief 回転リングの開始時からの累積回転角を求めます。
 * @param[in] _state ドラッグ開始時に固定した状態です。
 * @param[in] _currentMouse 現在のスクリーン座標です。
 * @return 回転角（度）です。
 */
float ComputeWorldGizmoRotationDegrees(const WorldGizmoDragState& _state, ImVec2 _currentMouse);
