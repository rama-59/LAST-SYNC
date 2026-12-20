#pragma once

#include <DirectXMath.h>

#include "03-Math/Quaternion.h"
#include "03-Math/Vector.h"
#include "99-ThirdParty/Include/imgui/imgui.h"

/** @brief エディタの3D選択で使用するワールドレイです。 */
struct EditorRay
{
    Vector3 m_origin{};
    Vector3 m_direction{ 0.0f, 0.0f, 1.0f };
};

/** @brief スクリーン点から非転置View/Projectionを使ってワールドレイを生成します。 */
EditorRay ScreenPointToRay(const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, ImVec2 _point, ImVec2 _screenSize);
/** @brief ワールドレイと回転OBBの交差距離を求めます。 */
bool RayIntersectsObb(const EditorRay& _ray, const Vector3& _position, const Quaternion& _rotation, const Vector3& _halfExtents, float& _outDistance);
/** @brief ワールド点をクライアント座標へ射影します。 */
bool ProjectWorldToScreen(const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection, const Vector3& _point, ImVec2 _screenSize, ImVec2& _outScreen);

