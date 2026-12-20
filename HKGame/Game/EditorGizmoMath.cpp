#include "EditorGizmoMath.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
    constexpr float VECTOR_EPSILON = 0.00001f;
    constexpr float MINIMUM_AXIS_HANDLE_PIXELS = 12.0f;
    constexpr float RADIANS_TO_DEGREES = 180.0f / DirectX::XM_PI;

    /** @brief 3Dベクトルを正規化して成否を返します。 */
    bool TryNormalize(const Vector3& _value, Vector3& _outNormalized)
    {
        const float lengthSquared = _value.x * _value.x + _value.y * _value.y + _value.z * _value.z;
        if (!std::isfinite(lengthSquared) || lengthSquared <= VECTOR_EPSILON * VECTOR_EPSILON)
        {
            return false;
        }
        const float inverseLength = 1.0f / std::sqrt(lengthSquared);
        _outNormalized = Vector3{ _value.x * inverseLength, _value.y * inverseLength, _value.z * inverseLength };
        return true;
    }

    /** @brief 二つの3Dベクトルの内積を取得します。 */
    float Dot(const Vector3& _left, const Vector3& _right)
    {
        return _left.x * _right.x + _left.y * _right.y + _left.z * _right.z;
    }

    /** @brief 二つの3Dベクトルの外積を取得します。 */
    Vector3 Cross(const Vector3& _left, const Vector3& _right)
    {
        return Vector3{
            _left.y * _right.z - _left.z * _right.y,
            _left.z * _right.x - _left.x * _right.z,
            _left.x * _right.y - _left.y * _right.x };
    }

    /** @brief 2Dベクトルを正規化して成否を返します。 */
    bool TryNormalizeScreen(const ImVec2& _value, ImVec2& _outNormalized)
    {
        const float lengthSquared = _value.x * _value.x + _value.y * _value.y;
        if (!std::isfinite(lengthSquared) || lengthSquared <= VECTOR_EPSILON * VECTOR_EPSILON)
        {
            return false;
        }
        const float inverseLength = 1.0f / std::sqrt(lengthSquared);
        _outNormalized = ImVec2(_value.x * inverseLength, _value.y * inverseLength);
        return true;
    }

    /** @brief ワールド点をImGuiビューポートを加味して投影します。 */
    bool ProjectWithViewportOffset(const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, const Vector3& _point, ImVec2 _screenSize, ImVec2 _viewportOffset, ImVec2& _outScreen)
    {
        if (!ProjectWorldToScreen(_view, _projection, _point, _screenSize, _outScreen))
        {
            return false;
        }
        _outScreen.x += _viewportOffset.x;
        _outScreen.y += _viewportOffset.y;
        return true;
    }

    /** @brief View行列からカメラ位置とワールド基底を取得します。 */
    bool TryGetCameraBasis(const DirectX::XMFLOAT4X4& _view, Vector3& _outPosition, Vector3& _outRight, Vector3& _outUp, Vector3& _outForward)
    {
        DirectX::XMVECTOR determinant;
        const DirectX::XMMATRIX inverseView = DirectX::XMMatrixInverse(
            &determinant,
            DirectX::XMLoadFloat4x4(&_view));
        if (!std::isfinite(DirectX::XMVectorGetX(determinant))
            || std::abs(DirectX::XMVectorGetX(determinant)) <= VECTOR_EPSILON)
        {
            return false;
        }
        DirectX::XMFLOAT3 position{};
        DirectX::XMFLOAT3 right{};
        DirectX::XMFLOAT3 up{};
        DirectX::XMFLOAT3 forward{};
        DirectX::XMStoreFloat3(&position, inverseView.r[3]);
        DirectX::XMStoreFloat3(&right, inverseView.r[0]);
        DirectX::XMStoreFloat3(&up, inverseView.r[1]);
        DirectX::XMStoreFloat3(&forward, inverseView.r[2]);
        _outPosition = Vector3{ position.x, position.y, position.z };
        if (!TryNormalize(Vector3{ right.x, right.y, right.z }, _outRight))
        {
            return false;
        }
        if (!TryNormalize(Vector3{ up.x, up.y, up.z }, _outUp))
        {
            return false;
        }
        return TryNormalize(Vector3{ forward.x, forward.y, forward.z }, _outForward);
    }

    /** @brief スクリーン点からリング上の最近傍ワールド点を取得します。 */
    Vector3 FindNearestRingPoint(const std::array<ImVec2, GizmoDrawDesc::ROTATION_RING_POINT_COUNT>& _screenPoints, const std::array<Vector3, GizmoDrawDesc::ROTATION_RING_POINT_COUNT>& _worldPoints, const std::array<bool, GizmoDrawDesc::ROTATION_RING_POINT_COUNT>* _frontPoints, ImVec2 _mouse)
    {
        float nearestDistanceSquared = (std::numeric_limits<float>::max)();
        Vector3 nearest{};
        for (std::size_t index = 0; index < _screenPoints.size(); ++index)
        {
            const std::size_t nextIndex = (index + 1) % _screenPoints.size();
            if (_frontPoints != nullptr && (!(*_frontPoints)[index] || !(*_frontPoints)[nextIndex]))
            {
                continue;
            }
            const ImVec2 segment(
                _screenPoints[nextIndex].x - _screenPoints[index].x,
                _screenPoints[nextIndex].y - _screenPoints[index].y);
            const float lengthSquared = segment.x * segment.x + segment.y * segment.y;
            // 射影後の線分が潰れた場合は、始点との距離で判定します。
            float ratio = 0.0f;
            if (lengthSquared > VECTOR_EPSILON)
            {
                ratio = std::clamp(((_mouse.x - _screenPoints[index].x) * segment.x
                    + (_mouse.y - _screenPoints[index].y) * segment.y) / lengthSquared, 0.0f, 1.0f);
            }
            const float deltaX = _screenPoints[index].x + segment.x * ratio - _mouse.x;
            const float deltaY = _screenPoints[index].y + segment.y * ratio - _mouse.y;
            const float distanceSquared = deltaX * deltaX + deltaY * deltaY;
            if (distanceSquared < nearestDistanceSquared)
            {
                nearestDistanceSquared = distanceSquared;
                nearest = _worldPoints[index] + (_worldPoints[nextIndex] - _worldPoints[index]) * ratio;
            }
        }
        return nearest;
    }
}

// 回転リング上の掴んだ点における画面上の接線方向を求める関数
bool ComputeRingScreenTangent(const Vector3& _center, const Vector3& _axis, const Vector3& _grabWorldPoint, const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, ImVec2 _screenSize, ImVec2& _outTangent)
{
    _outTangent = {};
    Vector3 normalizedAxis;
    Vector3 normalizedRadial;
    const Vector3 radial = _grabWorldPoint - _center;
    if (!TryNormalize(_axis, normalizedAxis))
    {
        return false;
    }
    if (!TryNormalize(radial, normalizedRadial))
    {
        return false;
    }
    const float radialLength = std::sqrt(Dot(radial, radial));
    Vector3 tangent = Cross(normalizedAxis, normalizedRadial);
    Vector3 normalizedTangent;
    if (!TryNormalize(tangent, normalizedTangent))
    {
        return false;
    }

    ImVec2 projectedGrab{};
    ImVec2 projectedTangent{};
    const float sampleDistance = (std::max)(radialLength * 0.05f, 0.01f);
    bool isProjectedTangentValid = ProjectWorldToScreen(_view, _projection, _grabWorldPoint, _screenSize, projectedGrab);
    if (isProjectedTangentValid)
    {
        isProjectedTangentValid = ProjectWorldToScreen(_view, _projection, _grabWorldPoint + normalizedTangent * sampleDistance, _screenSize, projectedTangent);
    }
    if (isProjectedTangentValid)
    {
        isProjectedTangentValid = std::sqrt(
            (projectedTangent.x - projectedGrab.x) * (projectedTangent.x - projectedGrab.x)
            + (projectedTangent.y - projectedGrab.y) * (projectedTangent.y - projectedGrab.y)) >= 1.0f;
    }
    if (isProjectedTangentValid)
    {
        isProjectedTangentValid = TryNormalizeScreen(ImVec2(projectedTangent.x - projectedGrab.x, projectedTangent.y - projectedGrab.y), _outTangent);
    }
    if (isProjectedTangentValid)
    {
        return true;
    }

    Vector3 cameraPosition{};
    Vector3 cameraRight{};
    Vector3 cameraUp{};
    Vector3 viewDirection{};
    if (!TryGetCameraBasis(_view, cameraPosition, cameraRight, cameraUp, viewDirection))
    {
        return false;
    }
    if (!TryNormalize(Cross(_axis, viewDirection), normalizedTangent))
    {
        return false;
    }
    if (!ProjectWorldToScreen(_view, _projection, _center, _screenSize, projectedGrab))
    {
        return false;
    }
    if (!ProjectWorldToScreen(_view, _projection, _center + normalizedTangent * sampleDistance, _screenSize, projectedTangent))
    {
        return false;
    }
    return TryNormalizeScreen(ImVec2(projectedTangent.x - projectedGrab.x, projectedTangent.y - projectedGrab.y), _outTangent);
}

// 接線方向へのマウス移動量から回転角を求める関数
float ComputeRingDragAngleDegrees(ImVec2 _tangent, ImVec2 _dragDelta, float _ringRadiusPixels)
{
    ImVec2 normalizedTangent{};
    if (!std::isfinite(_ringRadiusPixels) || _ringRadiusPixels <= VECTOR_EPSILON)
    {
        return 0.0f;
    }
    if (!TryNormalizeScreen(_tangent, normalizedTangent))
    {
        return 0.0f;
    }
    const float tangentialPixels = normalizedTangent.x * _dragDelta.x + normalizedTangent.y * _dragDelta.y;
    return tangentialPixels / _ringRadiusPixels * RADIANS_TO_DEGREES;
}

// マウスレイと軸を含む平面の交点から軸方向の移動量を求める関数
bool ComputeAxisDragDistance(const EditorRay& _ray, const Vector3& _origin, const Vector3& _axis, const Vector3& _viewDirection, float& _outDistance)
{
    _outDistance = 0.0f;
    Vector3 normalizedAxis{};
    Vector3 normalizedViewDirection{};
    if (!TryNormalize(_axis, normalizedAxis))
    {
        return false;
    }
    if (!TryNormalize(_viewDirection, normalizedViewDirection))
    {
        return false;
    }
    const Vector3 planeNormalUnnormalized = normalizedViewDirection - normalizedAxis * Dot(normalizedViewDirection, normalizedAxis);
    Vector3 planeNormal{};
    if (!TryNormalize(planeNormalUnnormalized, planeNormal))
    {
        return false;
    }
    Vector3 hitOffset{};
    if (!ComputePlaneDragOffset(_ray, _origin, planeNormal, hitOffset))
    {
        return false;
    }
    _outDistance = Dot(hitOffset, normalizedAxis);
    return std::isfinite(_outDistance);
}

// マウスレイと平面の交点から平面内の移動量を求める関数
bool ComputePlaneDragOffset(const EditorRay& _ray, const Vector3& _origin, const Vector3& _planeNormal, Vector3& _outOffset)
{
    _outOffset = {};
    Vector3 normalizedNormal{};
    if (!TryNormalize(_planeNormal, normalizedNormal))
    {
        return false;
    }
    const float denominator = Dot(_ray.m_direction, normalizedNormal);
    if (!std::isfinite(denominator) || std::abs(denominator) <= VECTOR_EPSILON)
    {
        return false;
    }
    const float distance = Dot(_origin - _ray.m_origin, normalizedNormal) / denominator;
    if (!std::isfinite(distance))
    {
        return false;
    }
    _outOffset = _ray.m_origin + _ray.m_direction * distance - _origin;
    return std::isfinite(_outOffset.x) && std::isfinite(_outOffset.y) && std::isfinite(_outOffset.z);
}

// ドラッグ量をスナップ刻みへ丸める関数
float SnapDragAmount(float _amount, float _step)
{
    if (!std::isfinite(_amount) || !std::isfinite(_step) || _step <= 0.0f)
    {
        return _amount;
    }
    return std::round(_amount / _step) * _step;
}

// World3Dギズモの描画値を生成する関数
bool BuildWorldGizmoDesc(const WorldGizmoFrame& _frame, const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, ImVec2 _screenSize, ImVec2 _viewportOffset, GizmoDrawDesc& _outDesc)
{
    _outDesc = {};
    _outDesc.m_space = GIZMO_SPACE::WORLD_3D;
    _outDesc.m_mode = _frame.m_mode;
    if (!ProjectWithViewportOffset(_view, _projection, _frame.m_center, _screenSize, _viewportOffset, _outDesc.m_centerScreen))
    {
        return false;
    }

    float maximumAxisPixels = 0.0f;
    for (int axisIndex = 0; axisIndex < 3; ++axisIndex)
    {
        ImVec2 endpoint{};
        if (!ProjectWithViewportOffset(_view, _projection, _frame.m_center + _frame.m_basis.m_axes[axisIndex], _screenSize, _viewportOffset, endpoint))
        {
            _outDesc.m_axisEnabled[axisIndex] = false;
            continue;
        }
        _outDesc.m_axisScreen[axisIndex] = ImVec2(
            endpoint.x - _outDesc.m_centerScreen.x,
            endpoint.y - _outDesc.m_centerScreen.y);
        const float pixels = std::sqrt(_outDesc.m_axisScreen[axisIndex].x * _outDesc.m_axisScreen[axisIndex].x + _outDesc.m_axisScreen[axisIndex].y * _outDesc.m_axisScreen[axisIndex].y);
        maximumAxisPixels = (std::max)(maximumAxisPixels, pixels);
    }
    if (maximumAxisPixels <= VECTOR_EPSILON)
    {
        for (bool& isEnabled : _outDesc.m_axisEnabled)
        {
            isEnabled = false;
        }
        return true;
    }

    if (_frame.m_mode != GIZMO_MODE::ROTATE)
    {
        for (int axisIndex = 0; axisIndex < 3; ++axisIndex)
        {
            const float axisPixels = std::sqrt(_outDesc.m_axisScreen[axisIndex].x * _outDesc.m_axisScreen[axisIndex].x + _outDesc.m_axisScreen[axisIndex].y * _outDesc.m_axisScreen[axisIndex].y);
            _outDesc.m_axisEnabled[axisIndex] = _outDesc.m_axisEnabled[axisIndex]
                && axisPixels / maximumAxisPixels * _outDesc.m_handlePixelLength >= MINIMUM_AXIS_HANDLE_PIXELS;
        }
    }

    float rotationRadiusPixels = 64.0f;
    if (_frame.m_rotationRadiusPixels > 0.0f)
    {
        rotationRadiusPixels = _frame.m_rotationRadiusPixels;
    }
    const float worldRadius = rotationRadiusPixels / maximumAxisPixels;
    Vector3 cameraPosition{};
    Vector3 cameraRight{};
    Vector3 cameraUp{};
    Vector3 cameraForward{};
    const bool hasCameraBasis = TryGetCameraBasis(_view, cameraPosition, cameraRight, cameraUp, cameraForward);

    if (_frame.m_mode == GIZMO_MODE::ROTATE)
    {
        constexpr float TWO_PI = DirectX::XM_PI * 2.0f;
        for (int axisIndex = 0; axisIndex < 3; ++axisIndex)
        {
            bool allProjected = true;
            const Vector3 firstAxis = _frame.m_basis.m_axes[(axisIndex + 1) % 3];
            const Vector3 secondAxis = _frame.m_basis.m_axes[(axisIndex + 2) % 3];
            for (std::size_t pointIndex = 0; pointIndex < GizmoDrawDesc::ROTATION_RING_POINT_COUNT; ++pointIndex)
            {
                const float angle = TWO_PI * static_cast<float>(pointIndex) / static_cast<float>(GizmoDrawDesc::ROTATION_RING_POINT_COUNT);
                const Vector3 point = _frame.m_center + (firstAxis * std::cos(angle) + secondAxis * std::sin(angle)) * worldRadius;
                _outDesc.m_worldRingPoints[axisIndex][pointIndex] = point;
                if (!ProjectWithViewportOffset(_view, _projection, point, _screenSize, _viewportOffset, _outDesc.m_rotationRings[axisIndex][pointIndex]))
                {
                    allProjected = false;
                    continue;
                }
                _outDesc.m_ringPointFront[axisIndex][pointIndex] = hasCameraBasis
                    && Dot(point - _frame.m_center, cameraPosition - _frame.m_center) >= 0.0f;
            }
            if (!allProjected)
            {
                for (std::size_t pointIndex = 0; pointIndex < GizmoDrawDesc::ROTATION_RING_POINT_COUNT; ++pointIndex)
                {
                    _outDesc.m_ringPointFront[axisIndex][pointIndex] = false;
                }
            }
            _outDesc.m_ringEnabled[axisIndex] = allProjected;
        }
        _outDesc.m_hasRotationRings = true;
        _outDesc.m_hasRingPointFront = true;

        if (hasCameraBasis)
        {
            bool allProjected = true;
            for (std::size_t pointIndex = 0; pointIndex < GizmoDrawDesc::ROTATION_RING_POINT_COUNT; ++pointIndex)
            {
                const float angle = TWO_PI * static_cast<float>(pointIndex) / static_cast<float>(GizmoDrawDesc::ROTATION_RING_POINT_COUNT);
                const Vector3 point = _frame.m_center + (cameraRight * std::cos(angle) + cameraUp * std::sin(angle)) * (worldRadius * 1.1f);
                _outDesc.m_viewRingWorldPoints[pointIndex] = point;
                const bool isProjected = ProjectWithViewportOffset(_view, _projection, point, _screenSize, _viewportOffset, _outDesc.m_viewRing[pointIndex]);
                if (!isProjected)
                {
                    allProjected = false;
                }
            }
            _outDesc.m_hasViewRing = allProjected;
        }
    }

    if (_frame.m_mode == GIZMO_MODE::TRANSLATE && hasCameraBasis)
    {
        for (int normalAxis = 0; normalAxis < 3; ++normalAxis)
        {
            const int firstIndex = (normalAxis + 1) % 3;
            const int secondIndex = (normalAxis + 2) % 3;
            if (!_outDesc.m_axisEnabled[firstIndex] || !_outDesc.m_axisEnabled[secondIndex])
            {
                continue;
            }
            const Vector3 firstAxis = _frame.m_basis.m_axes[firstIndex];
            const Vector3 secondAxis = _frame.m_basis.m_axes[secondIndex];
            // 操作面を、各軸のカメラに近い側へ配置します。
            float firstSign = -1.0f;
            if (Dot(firstAxis, cameraPosition - _frame.m_center) >= 0.0f)
            {
                firstSign = 1.0f;
            }
            float secondSign = -1.0f;
            if (Dot(secondAxis, cameraPosition - _frame.m_center) >= 0.0f)
            {
                secondSign = 1.0f;
            }
            const float nearDistance = worldRadius * 0.25f;
            const float farDistance = worldRadius * 0.625f;
            const Vector3 corners[4]{
                _frame.m_center + firstAxis * (firstSign * nearDistance) + secondAxis * (secondSign * nearDistance),
                _frame.m_center + firstAxis * (firstSign * farDistance) + secondAxis * (secondSign * nearDistance),
                _frame.m_center + firstAxis * (firstSign * farDistance) + secondAxis * (secondSign * farDistance),
                _frame.m_center + firstAxis * (firstSign * nearDistance) + secondAxis * (secondSign * farDistance) };
            bool allProjected = true;
            for (int cornerIndex = 0; cornerIndex < 4; ++cornerIndex)
            {
                const bool isProjected = ProjectWithViewportOffset(_view, _projection, corners[cornerIndex], _screenSize, _viewportOffset, _outDesc.m_planeQuads[normalAxis][cornerIndex]);
                if (!isProjected)
                {
                    allProjected = false;
                }
            }
            float signedTwiceArea = 0.0f;
            for (int cornerIndex = 0; cornerIndex < 4; ++cornerIndex)
            {
                const ImVec2& first = _outDesc.m_planeQuads[normalAxis][cornerIndex];
                const ImVec2& second = _outDesc.m_planeQuads[normalAxis][(cornerIndex + 1) % 4];
                signedTwiceArea += first.x * second.y - first.y * second.x;
            }
            _outDesc.m_planeEnabled[normalAxis] = allProjected && std::abs(signedTwiceArea) >= 2.0f;
        }
    }
    return true;
}

// World3Dギズモのドラッグ開始値を固定する関数
bool BeginWorldGizmoDrag(const WorldGizmoFrame& _frame, const GizmoDrawDesc& _desc, const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, ImVec2 _screenSize, ImVec2 _viewportOffset, ImVec2 _mouse, const EditorRay& _startRay, const Vector3& _viewDirection, int _handleId, WorldGizmoDragState& _outState)
{
    _outState = {};
    _outState.m_frame = _frame;
    _outState.m_startMouse = _mouse;
    if (_frame.m_rotationRadiusPixels > 0.0f)
    {
        _outState.m_ringRadiusPixels = _frame.m_rotationRadiusPixels;
    }
    else
    {
        _outState.m_ringRadiusPixels = 64.0f;
    }
    _outState.m_viewDirection = _viewDirection;
    if (_handleId == 13)
    {
        _outState.m_isValid = true;
        return true;
    }
    if (_handleId >= 10 && _handleId <= 12)
    {
        const int axisIndex = _handleId - 10;
        _outState.m_axis = _frame.m_basis.m_axes[axisIndex];
        if (_frame.m_mode == GIZMO_MODE::ROTATE)
        {
            const Vector3 grabPoint = FindNearestRingPoint(
                _desc.m_rotationRings[axisIndex], _desc.m_worldRingPoints[axisIndex], &_desc.m_ringPointFront[axisIndex], _mouse);
            _outState.m_hasRingTangent = ComputeRingScreenTangent(_frame.m_center, _outState.m_axis, grabPoint, _view, _projection, _screenSize, _outState.m_ringTangent);
            _outState.m_isValid = _outState.m_hasRingTangent;
            return _outState.m_isValid;
        }
        _outState.m_hasAxisDistance = ComputeAxisDragDistance(_startRay, _frame.m_center, _outState.m_axis, _viewDirection, _outState.m_startAxisDistance);
        _outState.m_isValid = _outState.m_hasAxisDistance;
        return _outState.m_isValid;
    }
    if (_handleId == 14 && _frame.m_mode == GIZMO_MODE::ROTATE)
    {
        Vector3 normalizedViewDirection{};
        if (!TryNormalize(_viewDirection, normalizedViewDirection))
        {
            return false;
        }
        _outState.m_axis = normalizedViewDirection;
        _outState.m_ringRadiusPixels *= 1.1f;
        const Vector3 grabPoint = FindNearestRingPoint(_desc.m_viewRing, _desc.m_viewRingWorldPoints, nullptr, _mouse);
        _outState.m_hasRingTangent = ComputeRingScreenTangent(_frame.m_center, _outState.m_axis, grabPoint, _view, _projection, _screenSize, _outState.m_ringTangent);
        _outState.m_isValid = _outState.m_hasRingTangent;
        return _outState.m_isValid;
    }
    if (_handleId >= 15 && _handleId <= 17 && _frame.m_mode == GIZMO_MODE::TRANSLATE)
    {
        _outState.m_axis = _frame.m_basis.m_axes[_handleId - 15];
        _outState.m_hasPlaneOffset = ComputePlaneDragOffset(_startRay, _frame.m_center, _outState.m_axis, _outState.m_startPlaneOffset);
        _outState.m_isValid = _outState.m_hasPlaneOffset;
        return _outState.m_isValid;
    }
    return false;
}

// 軸ドラッグの開始時からの累積移動量を求める関数
bool ComputeWorldGizmoAxisAmount(const WorldGizmoDragState& _state, const EditorRay& _currentRay, float& _outAmount)
{
    _outAmount = 0.0f;
    if (!_state.m_isValid || !_state.m_hasAxisDistance)
    {
        return false;
    }
    float currentDistance = 0.0f;
    if (!ComputeAxisDragDistance(_currentRay, _state.m_frame.m_center, _state.m_axis, _state.m_viewDirection, currentDistance))
    {
        return false;
    }
    _outAmount = currentDistance - _state.m_startAxisDistance;
    return std::isfinite(_outAmount);
}

// 平面ドラッグの開始時からの累積移動量を求める関数
bool ComputeWorldGizmoPlaneOffset(const WorldGizmoDragState& _state, const EditorRay& _currentRay, Vector3& _outOffset)
{
    _outOffset = {};
    if (!_state.m_isValid || !_state.m_hasPlaneOffset)
    {
        return false;
    }
    Vector3 currentOffset{};
    if (!ComputePlaneDragOffset(_currentRay, _state.m_frame.m_center, _state.m_axis, currentOffset))
    {
        return false;
    }
    _outOffset = currentOffset - _state.m_startPlaneOffset;
    return true;
}

// 回転リングの開始時からの累積回転角を求める関数
float ComputeWorldGizmoRotationDegrees(const WorldGizmoDragState& _state, ImVec2 _currentMouse)
{
    if (!_state.m_isValid || !_state.m_hasRingTangent)
    {
        return 0.0f;
    }
    return ComputeRingDragAngleDegrees(
        _state.m_ringTangent,
        ImVec2(_currentMouse.x - _state.m_startMouse.x, _currentMouse.y - _state.m_startMouse.y),
        _state.m_ringRadiusPixels);
}
