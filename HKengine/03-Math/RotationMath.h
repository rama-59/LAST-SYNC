#pragma once

#include <algorithm>
#include <cmath>
#include "Vector.h"

namespace RotationMath
{
    // 2方向間の最短回転を作ります。反対向きでは直交する軸を選びます。
    inline DirectX::SimpleMath::Matrix RotateBetween(Vector3 from, Vector3 to)
    {
        using namespace DirectX::SimpleMath;
        from.Normalize();
        to.Normalize();
        const Vector3 cross = from.Cross(to);
        Quaternion rotation(cross.x, cross.y, cross.z, 1.0f + std::clamp(from.Dot(to), -1.0f, 1.0f));
        if (rotation.LengthSquared() < 1.0e-10f)
        {
            Vector3 axis = from.Cross(std::abs(from.y) < 0.9f ? Vector3{0, 1, 0} : Vector3{1, 0, 0});
            axis.Normalize();
            return Matrix::CreateFromAxisAngle(axis, DirectX::XM_PI);
        }
        rotation.Normalize();
        return Matrix::CreateFromQuaternion(rotation);
    }
}
