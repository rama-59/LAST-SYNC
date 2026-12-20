#pragma once

#include "03-Math/Vector.h"

/**
 * @brief プレイヤー生成時に使用するワールド位置とY軸回転を保持します。
 */
struct SpawnPoint
{
    Vector3 m_position{ 0.0f, 0.0f, 0.0f }; //!< プレイヤーを生成するワールド位置です。
    float m_yawDegrees = 0.0f; //!< プレイヤー生成時のY軸回転角度です。
};

