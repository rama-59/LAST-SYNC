#pragma once

#include <cstdint>

/**
 * @brief 折り返しを考慮して通番aがbより新しいか判定します。
 * @details uint16_tの減算結果をint16_tとして扱い、65535の次を0として比較します。
 *          この比較は、比較する二つの通番の距離が通番空間の半分未満であることを前提にします。
 * @param[in] _a 比較する通番です。
 * @param[in] _b 基準となる通番です。
 * @return aがbより新しい場合はtrueを返します。
 */
inline bool IsSequenceNewer(std::uint16_t _a, std::uint16_t _b)
{
    return static_cast<std::int16_t>(_a - _b) > 0;
}
