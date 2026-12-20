#pragma once

#include <cstdint>

/**
 * @brief ゲームオブジェクトを識別するID型です。
 */
using ObjectId = std::uint32_t;

/**
 * @brief 無効なオブジェクトIDを表す定数です。
 */
constexpr ObjectId INVALID_OBJECT_ID = 0;

/**
 * @brief ObjectIdが有効な値かを確認します。
 * @param[in] _id 確認するオブジェクトIDです。
 * @return 有効なIDならtrue、無効なIDならfalseを返します。
 */
inline bool IsValidObjectId(ObjectId _id)
{
    return _id != INVALID_OBJECT_ID;
}


