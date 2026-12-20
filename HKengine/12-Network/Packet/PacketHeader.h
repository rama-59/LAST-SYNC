#pragma once

#include <cstdint> // uint16_t

#include "PacketType.h"

/**
 * @brief ネットワークパケットのヘッダー情報を表す構造体です。
 */
struct PacketHeader
{
    PACKET_TYPE m_type = PACKET_TYPE::NONE;
    std::uint16_t m_payloadSize = 0;
    std::uint16_t m_reliableAck = 0;
};
