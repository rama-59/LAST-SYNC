//このファイルは、
// UDP通信で使用する送信元または送信先のエンドポイント情報を表す構造体 `NetworkEndpoint` を定義しています。
// 通信相手のIP/ポートと、受信時に得た返信元アドレスを保持します。

#pragma once

#include <cstdint>
#include <string>

/**
 * @brief UDP通信で使用する送信元または送信先のエンドポイント情報です。
 */
struct NetworkEndpoint
{
    std::string m_ipAddress; //!< IPアドレスです。
    std::uint16_t m_port = 0; //!< ポート番号です。
    // ローカル受信情報です。パケットには載せず、相手の識別・表示にも使用しません。
    // 遅延Transportが受信を保留しても、要求を受けたIPから返信できるように運びます。
    std::string m_localIpAddress;
    std::uint32_t m_localInterfaceIndex = 0;
};

/**
 * @brief エンドポイントをIPv4/IPv6で曖昧にならない表示文字列へ変換します。
 * @details IPとポートを連結し、IPv6の場合はIPを角括弧で囲んだ文字列を返します。
 * @param[in] _endpoint 変換対象です。
 * @return IPv4はaddress:port、IPv6は[address]:portです。
 */
std::string FormatEndpoint(const NetworkEndpoint& _endpoint);
