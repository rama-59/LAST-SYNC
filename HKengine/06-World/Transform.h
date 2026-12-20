#pragma once

#include "03-Math/Quaternion.h"
#include "03-Math/Vector.h"

/**
 * @brief オブジェクトの位置、姿勢、スケールを表す構造体です。
 */
struct Transform
{
    Vector3 m_position = Vector3{ 0.0f, 0.0f, 0.0f }; //!< ワールド上の位置です。
    Quaternion m_rotation = Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }; //!< ワールド上の姿勢です。
    Vector3 m_scale = Vector3{ 1.0f, 1.0f, 1.0f }; //!< オブジェクトの拡大率です。
};

