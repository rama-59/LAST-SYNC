#include "EditorPick.h"

#include <algorithm>
#include <cmath>

using namespace DirectX;

/** @brief スクリーン点から非転置View/Projectionを使ってワールドレイを生成します。 */
EditorRay ScreenPointToRay(const XMFLOAT4X4& _view, const XMFLOAT4X4& _projection, ImVec2 _point, ImVec2 _screenSize)
{
    const XMMATRIX viewMatrix = XMLoadFloat4x4(&_view);
    const XMMATRIX projectionMatrix = XMLoadFloat4x4(&_projection);
    const XMMATRIX identity = XMMatrixIdentity();
    const XMVECTOR nearPoint = XMVector3Unproject(XMVectorSet(_point.x, _point.y, 0.0f, 1.0f), 0.0f, 0.0f, _screenSize.x, _screenSize.y, 0.0f, 1.0f, projectionMatrix, viewMatrix, identity);
    const XMVECTOR farPoint = XMVector3Unproject(XMVectorSet(_point.x, _point.y, 1.0f, 1.0f), 0.0f, 0.0f, _screenSize.x, _screenSize.y, 0.0f, 1.0f, projectionMatrix, viewMatrix, identity);
    XMFLOAT3 nearValue{};
    XMFLOAT3 directionValue{};
    XMStoreFloat3(&nearValue, nearPoint);
    XMStoreFloat3(&directionValue, XMVector3Normalize(XMVectorSubtract(farPoint, nearPoint)));
    return { Vector3(nearValue.x, nearValue.y, nearValue.z), Vector3(directionValue.x, directionValue.y, directionValue.z) };
}

/** @brief ワールドレイと回転OBBの交差距離を求めます。 */
bool RayIntersectsObb(const EditorRay& _ray, const Vector3& _position, const Quaternion& _rotation, const Vector3& _halfExtents, float& _outDistance)
{
    Quaternion inverse;
    _rotation.Conjugate(inverse);
    const Vector3 localOrigin = Vector3::Transform(_ray.m_origin - _position, inverse);
    const Vector3 localDirection = Vector3::Transform(_ray.m_direction, inverse);
    float nearDistance = 0.0f;
    float farDistance = 1000000.0f;
    const float origins[3]{ localOrigin.x, localOrigin.y, localOrigin.z };
    const float directions[3]{ localDirection.x, localDirection.y, localDirection.z };
    const float extents[3]{ (std::max)(_halfExtents.x, 0.01f), (std::max)(_halfExtents.y, 0.01f), (std::max)(_halfExtents.z, 0.01f) };
    for (int axis = 0; axis < 3; ++axis)
    {
        // 面と平行なレイは、この軸の範囲外から箱へ入れません。
        if (std::abs(directions[axis]) < 0.00001f)
        {
            if (origins[axis] < -extents[axis] || origins[axis] > extents[axis])
            {
                return false;
            }
            continue;
        }
        float first = (-extents[axis] - origins[axis]) / directions[axis];
        float second = (extents[axis] - origins[axis]) / directions[axis];
        if (first > second)
        {
            std::swap(first, second);
        }
        nearDistance = (std::max)(nearDistance, first);
        farDistance = (std::min)(farDistance, second);
        if (nearDistance > farDistance)
        {
            return false;
        }
    }
    if (farDistance < 0.0f)
    {
        return false;
    }
    if (nearDistance >= 0.0f)
    {
        _outDistance = nearDistance;
    }
    else
    {
        _outDistance = farDistance;
    }
    return true;
}

/** @brief ワールド点をクライアント座標へ射影します。 */
bool ProjectWorldToScreen(const XMFLOAT4X4& _view, const XMFLOAT4X4& _projection, const Vector3& _point, ImVec2 _screenSize, ImVec2& _outScreen)
{
    const XMFLOAT3 pointValue(_point.x, _point.y, _point.z);
    const XMVECTOR projected = XMVector3Project(XMLoadFloat3(&pointValue), 0.0f, 0.0f, _screenSize.x, _screenSize.y, 0.0f, 1.0f, XMLoadFloat4x4(&_projection), XMLoadFloat4x4(&_view), XMMatrixIdentity());
    XMFLOAT3 value{};
    XMStoreFloat3(&value, projected);
    // 射影できない点や奥行き範囲外の点を、画面上の選択位置として使いません。
    if (!std::isfinite(value.x) || !std::isfinite(value.y) || value.z < 0.0f || value.z > 1.0f)
    {
        return false;
    }
    _outScreen = ImVec2(value.x, value.y);
    return true;
}

