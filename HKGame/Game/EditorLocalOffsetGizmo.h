#pragma once

#include <cstdint>

#include <DirectXMath.h>

#include "03-Math/Vector.h"

/** @brief ギズモの3軸をワールド空間で表した基底です。 */
struct GizmoAxisBasis
{
    Vector3 m_axes[3]{
        Vector3{ 1.0f, 0.0f, 0.0f },
        Vector3{ 0.0f, 1.0f, 0.0f },
        Vector3{ 0.0f, 0.0f, 1.0f } };
};

/** @brief ギズモ軸の基準空間です。 */
enum class GIZMO_SPACE_MODE : std::uint8_t
{
    LOCAL,
    WORLD,
};

/**
 * @brief ワールド空間のドラッグ量を親行列に対するローカル位置オフセットへ変換します。
 * @param[in] _worldDelta ドラッグで得たワールド空間の移動量です。
 * @param[in] _parentMatrix ローカルオフセットに掛かる親側の行列です。
 * @return ローカル空間でpositionOffsetへ加算する差分です。
 * @note 親行列が特異な場合はゼロベクトルを返します。
 */
Vector3 ConvertWorldDeltaToLocalOffset(
    const Vector3& _worldDelta,
    const DirectX::XMMATRIX& _parentMatrix);

/**
 * @brief 親行列の線形成分から正規化済みのワールド基底を作成します。
 * @param[in] _parentMatrix ローカル値に掛かる親側の行列です。
 * @return 各ローカル軸に対応するワールド方向です。退化時はワールド軸を返します。
 */
GizmoAxisBasis MakeLocalAxisBasis(const DirectX::XMMATRIX& _parentMatrix);

/**
 * @brief オイラー角へローカル軸まわりの回転を合成します。
 * @param[in] _eulerDegrees 現在のXYZオイラー角（度）です。
 * @param[in] _localAxis 回転軸です。ローカル空間で指定します。
 * @param[in] _angleDegrees 追加する回転角（度）です。
 * @return 合成後のXYZオイラー角（度）です。
 * @note 合成後の姿勢は「元の回転 × 軸回転」と一致します。
 */
Vector3 ComposeEulerDegreesWithAxisRotation(
    const Vector3& _eulerDegrees,
    const Vector3& _localAxis,
    float _angleDegrees);

/**
 * @brief ギズモ中心まわりにマウスが動いた角度を求めます。
 * @param[in] _centerX ギズモ中心のスクリーンX座標です。
 * @param[in] _centerY ギズモ中心のスクリーンY座標です。
 * @param[in] _previousX 前フレームのマウスX座標です。
 * @param[in] _previousY 前フレームのマウスY座標です。
 * @param[in] _currentX 現在のマウスX座標です。
 * @param[in] _currentY 現在のマウスY座標です。
 * @return 反時計回りを正とする角度（度）です。中心に近すぎる場合は0です。
 */
float ComputeScreenDragAngleDegrees(
    float _centerX,
    float _centerY,
    float _previousX,
    float _previousY,
    float _currentX,
    float _currentY);

