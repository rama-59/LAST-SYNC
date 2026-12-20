#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "12-Network/Connection/ConnectionControlMessages.h"

class ByteWriter;

namespace ConnectionControlSerializer
{
    inline constexpr std::size_t PING_PONG_PAYLOAD_SIZE = sizeof(std::uint32_t) * 2;
    inline constexpr std::size_t DISCONNECT_PAYLOAD_SIZE = sizeof(std::uint8_t);
    inline constexpr std::size_t RUNTIME_NETWORK_SETTINGS_PAYLOAD_SIZE =
        sizeof(std::uint32_t) * 3 + sizeof(float);
    // Ping/Pongの本文を書き込みます。
    // 時刻値とサーバーTickを一時バッファへ順に書き、出力先へ追加します。
    bool WritePingPong(ByteWriter& _writer, const PingPongMessage& _message);
    // Ping/Pongの本文を読み取ります。
    // 固定長を確認して時刻値とサーバーTickを復元し、全項目の読み取り成功時に出力を更新します。
    bool ReadPingPong(std::span<const std::uint8_t> _payload, PingPongMessage& _message);
    // 切断通知の本文を書き込みます。
    // 許可された切断理由かを確認し、理由を1バイトで出力先へ追加します。
    bool WriteDisconnect(ByteWriter& _writer, const DisconnectMessage& _message);
    // 切断通知の本文を読み取ります。
    // 本文が1バイトであることと理由の有効性を確認し、成功時だけ出力を更新します。
    bool ReadDisconnect(std::span<const std::uint8_t> _payload, DisconnectMessage& _message);
    // 実行中のネットワーク設定を書き込みます。
    // 版・送信間隔・補間遅延・補正速度を検証し、一時バッファにまとめて出力先へ追加します。
    bool WriteRuntimeNetworkSettings(
        ByteWriter& _writer,
        const RuntimeNetworkSettingsMessage& _message);
    // 実行中のネットワーク設定を読み取ります。
    // 固定長と各設定値の範囲を検証し、成功時だけ復元結果を出力へ反映します。
    bool ReadRuntimeNetworkSettings(
        std::span<const std::uint8_t> _payload,
        RuntimeNetworkSettingsMessage& _message);

}
