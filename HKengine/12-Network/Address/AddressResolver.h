#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "12-Network/NetworkEndpoint.h"

/**
 * @brief ホスト名をUDP接続候補へ解決します。
 * @details 表示用の角括弧を外してgetaddrinfoへ問い合わせ、各結果をNetworkEndpointへ変換します。
 */
std::vector<NetworkEndpoint> ResolveEndpoints(const std::string& _host, std::uint16_t _port);
/**
 * @brief IPv6優先でアドレス族を交互に並べます。
 * @details IP・ポートの重複を除いてアドレス族別に分け、IPv6から1件ずつ交互に取り出します。
 */
std::vector<NetworkEndpoint> OrderForHappyEyeballs(std::vector<NetworkEndpoint> _endpoints);
