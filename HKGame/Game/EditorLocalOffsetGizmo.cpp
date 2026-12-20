#include "EditorLocalOffsetGizmo.h"

#include <cmath>

#include <algorithm>

namespace
{
    constexpr float DEGREES_TO_RADIANS = DirectX::XM_PI / 180.0f;
    constexpr float RADIANS_TO_DEGREES = 180.0f / DirectX::XM_PI;
    constexpr float AXIS_LENGTH_EPSILON = 0.000001f;
    constexpr float GIMBAL_LOCK_COSINE_EPSILON = 0.00001f;

    // 有限なベクトル値か確認する関数
    bool IsFiniteVector(const Vector3& _value)
    {
        return std::isfinite(_value.x)
            && std::isfinite(_value.y)
            && std::isfinite(_value.z);
    }

    // ベクトルを正規化し、退化時の成否を返す関数
    bool TryNormalizeVector(
        const DirectX::XMVECTOR& _value,
        DirectX::XMVECTOR& _normalized)
    {
        const float lengthSquared = DirectX::XMVectorGetX(
            DirectX::XMVector3LengthSq(_value));
        if (!std::isfinite(lengthSquared)
            || lengthSquared <= AXIS_LENGTH_EPSILON * AXIS_LENGTH_EPSILON)
        {
            return false;
        }

        _normalized = DirectX::XMVector3Normalize(_value);
        DirectX::XMFLOAT3 normalizedValue{};
        DirectX::XMStoreFloat3(&normalizedValue, _normalized);
        return std::isfinite(normalizedValue.x)
            && std::isfinite(normalizedValue.y)
            && std::isfinite(normalizedValue.z);
    }

    // 角度を-180度から180度の範囲へ正規化する関数
    float NormalizeDegrees(float _degrees)
    {
        constexpr float FULL_CIRCLE_DEGREES = 360.0f;
        while (_degrees > 180.0f)
        {
            _degrees -= FULL_CIRCLE_DEGREES;
        }
        while (_degrees < -180.0f)
        {
            _degrees += FULL_CIRCLE_DEGREES;
        }
        return _degrees;
    }
}

// ワールド空間のドラッグ量を親行列のローカル空間へ逆変換する関数
Vector3 ConvertWorldDeltaToLocalOffset(
    const Vector3& _worldDelta,
    const DirectX::XMMATRIX& _parentMatrix)
{
    DirectX::XMMATRIX linearMatrix = _parentMatrix;
    linearMatrix.r[3] = DirectX::XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);

    DirectX::XMVECTOR determinant;
    const DirectX::XMMATRIX inverseLinearMatrix =
        DirectX::XMMatrixInverse(&determinant, linearMatrix);
    const float determinantValue = DirectX::XMVectorGetX(determinant);
    if (!std::isfinite(determinantValue) || std::abs(determinantValue) <= 0.000001f)
    {
        return Vector3{};
    }

    const DirectX::XMVECTOR source = DirectX::XMVectorSet(
        _worldDelta.x, _worldDelta.y, _worldDelta.z, 0.0f);
    const DirectX::XMVECTOR local = DirectX::XMVector3TransformNormal(
        source, inverseLinearMatrix);
    DirectX::XMFLOAT3 localValue{};
    DirectX::XMStoreFloat3(&localValue, local);
    if (!std::isfinite(localValue.x)
        || !std::isfinite(localValue.y)
        || !std::isfinite(localValue.z))
    {
        return Vector3{};
    }
    return Vector3{ localValue.x, localValue.y, localValue.z };
}

// 親行列の線形成分からギズモのワールド基底を作成する関数
GizmoAxisBasis MakeLocalAxisBasis(const DirectX::XMMATRIX& _parentMatrix)
{
    GizmoAxisBasis basis;
    for (int axisIndex = 0; axisIndex < 3; ++axisIndex)
    {
        DirectX::XMVECTOR normalized;
        if (!TryNormalizeVector(_parentMatrix.r[axisIndex], normalized))
        {
            continue;
        }

        DirectX::XMFLOAT3 axis{};
        DirectX::XMStoreFloat3(&axis, normalized);
        basis.m_axes[axisIndex] = Vector3{ axis.x, axis.y, axis.z };
    }
    return basis;
}

// オイラー角へローカル軸まわりの回転をクォータニオン合成する関数
Vector3 ComposeEulerDegreesWithAxisRotation(
    const Vector3& _eulerDegrees,
    const Vector3& _localAxis,
    float _angleDegrees)
{
    if (!IsFiniteVector(_eulerDegrees) || !IsFiniteVector(_localAxis)
        || !std::isfinite(_angleDegrees))
    {
        return _eulerDegrees;
    }

    const DirectX::XMVECTOR axis = DirectX::XMVectorSet(
        _localAxis.x, _localAxis.y, _localAxis.z, 0.0f);
    DirectX::XMVECTOR normalizedAxis;
    if (!TryNormalizeVector(axis, normalizedAxis))
    {
        return _eulerDegrees;
    }

    const DirectX::XMVECTOR current = DirectX::XMQuaternionRotationRollPitchYaw(
        _eulerDegrees.x * DEGREES_TO_RADIANS,
        _eulerDegrees.y * DEGREES_TO_RADIANS,
        _eulerDegrees.z * DEGREES_TO_RADIANS);
    const DirectX::XMVECTOR delta = DirectX::XMQuaternionRotationAxis(
        normalizedAxis,
        _angleDegrees * DEGREES_TO_RADIANS);
    const DirectX::XMVECTOR composed = DirectX::XMQuaternionNormalize(
        DirectX::XMQuaternionMultiply(current, delta));
    const DirectX::XMMATRIX rotation = DirectX::XMMatrixRotationQuaternion(composed);

    DirectX::XMFLOAT4X4 matrix{};
    DirectX::XMStoreFloat4x4(&matrix, rotation);
    const float clampedNegativeSinPitch = (std::clamp)(-matrix._32, -1.0f, 1.0f);
    const float pitch = std::asin(clampedNegativeSinPitch);
    const float cosinePitch = std::cos(pitch);
    float yaw = 0.0f;
    float roll = 0.0f;
    if (std::abs(cosinePitch) > GIMBAL_LOCK_COSINE_EPSILON)
    {
        yaw = std::atan2(matrix._31, matrix._33);
        roll = std::atan2(matrix._12, matrix._22);
    }
    else
    {
        // ジンバルロック時はロールを0へ寄せ、残りの回転をヨーへまとめます。
        if (pitch >= 0.0f)
        {
            yaw = std::atan2(-matrix._13, matrix._11);
        }
        else
        {
            yaw = std::atan2(matrix._13, matrix._11);
        }
    }

    return Vector3{
        NormalizeDegrees(pitch * RADIANS_TO_DEGREES),
        NormalizeDegrees(yaw * RADIANS_TO_DEGREES),
        NormalizeDegrees(roll * RADIANS_TO_DEGREES) };
}

// ギズモ中心まわりのスクリーン回転角を求める関数
float ComputeScreenDragAngleDegrees(
    float _centerX,
    float _centerY,
    float _previousX,
    float _previousY,
    float _currentX,
    float _currentY)
{
    if (!std::isfinite(_centerX) || !std::isfinite(_centerY)
        || !std::isfinite(_previousX) || !std::isfinite(_previousY)
        || !std::isfinite(_currentX) || !std::isfinite(_currentY))
    {
        return 0.0f;
    }

    const float previousOffsetX = _previousX - _centerX;
    const float previousOffsetY = _previousY - _centerY;
    const float currentOffsetX = _currentX - _centerX;
    const float currentOffsetY = _currentY - _centerY;
    constexpr float MINIMUM_RADIUS_PIXELS = 4.0f;
    const float minimumRadiusSquared = MINIMUM_RADIUS_PIXELS * MINIMUM_RADIUS_PIXELS;
    if (previousOffsetX * previousOffsetX + previousOffsetY * previousOffsetY
            < minimumRadiusSquared
        || currentOffsetX * currentOffsetX + currentOffsetY * currentOffsetY
            < minimumRadiusSquared)
    {
        return 0.0f;
    }

    const float previousAngle = std::atan2(-previousOffsetY, previousOffsetX);
    const float currentAngle = std::atan2(-currentOffsetY, currentOffsetX);
    return NormalizeDegrees((currentAngle - previousAngle) * RADIANS_TO_DEGREES);
}


