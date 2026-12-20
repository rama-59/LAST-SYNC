#pragma once

#include <cstdint>

/**
 * @brief ネットワーククライアントを識別するID型です。
 */
using ClientId = std::uint32_t;

/**
 * @brief 無効なクライアントIDを表す定数です。
 */
constexpr ClientId INVALID_CLIENT_ID = 0;

/**
 * @brief ClientIdが有効な値かを確認します。
 * @details 無効値の0と比較し、それ以外の値を有効として扱います。
 * @param[in] _id 確認するクライアントIDです。
 * @return 有効なIDならtrue、無効なIDならfalseを返します。
 */
inline bool IsValidClientId(ClientId _id)
{
    return _id != INVALID_CLIENT_ID;
}
