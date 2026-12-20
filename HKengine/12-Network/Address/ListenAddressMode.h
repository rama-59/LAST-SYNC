#pragma once

#include <cstdint>

/**
 * @brief UDPソケットが待受するアドレスファミリを表します。
 */
enum class LISTEN_ADDRESS_MODE : std::uint8_t
{
    DUAL_STACK,
    IPV4_ONLY,
    IPV6_ONLY,
};
