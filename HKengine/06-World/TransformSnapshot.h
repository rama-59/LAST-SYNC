#pragma once

#include <cstdint>

#include "01-Core/ObjectId.h"
#include "Transform.h"

/**
 * @brief ゲームオブジェクトのTransform状態を特定ティックで保存する構造体です。
 */
struct TransformSnapshot
{
    std::uint32_t m_tick = 0; //!< スナップショットを取得したゲームティックです。
    ObjectId m_objectId = INVALID_OBJECT_ID; //!< 対象オブジェクトのIDです。
    Transform m_transform{}; //!< 保存されたTransformです。
};

