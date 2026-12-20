#pragma once

#include <string>

#include "12-Network/SocketPlatform.h"

#include "12-Network/NetworkEndpoint.h"
#include "SocketEndpointKey.h"

/**
 * @brief sockaddrを正規化キーへ変換します。
 * @details IPv4をmapped形式へ揃え、IPv6のスコープとホスト順のポートをキーへ保存します。
 */
SocketEndpointKey CreateSocketEndpointKey(const sockaddr_storage& _address);
/**
 * @brief NetworkEndpointをIPv6 sockaddrへ変換します。
 * @details 数値IPv6を解析し、失敗時は数値IPv4をmapped形式へ変換してポートとともに格納します。
 */
bool CreateSocketAddress(const NetworkEndpoint& _endpoint, sockaddr_in6& _outAddress);
/**
 * @brief IPv6 sockaddrをNetworkEndpointへ変換します。
 * @details アドレス族に応じて数値IP文字列とポートを取得し、IPv4埋め込み形式はIPv4表記へ戻します。
 */
NetworkEndpoint CreateNetworkEndpoint(const sockaddr_storage& _address);
/**
 * @brief エンドポイントを表示用文字列へ変換します。
 * @details IPとポートを連結し、IPv6の場合はIPを角括弧で囲んだ文字列を返します。
 */
std::string FormatEndpoint(const NetworkEndpoint& _endpoint);
/**
 * @brief 角括弧付きIPv6ホスト名から角括弧を取り除きます。
 * @details 先頭が[かつ末尾が]の場合だけ両端を取り除き、それ以外は入力をそのまま返します。
 */
std::string StripEndpointBrackets(const std::string& _host);

