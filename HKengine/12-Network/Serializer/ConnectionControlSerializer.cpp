// 【接続を維持・終了する制御メッセージ】
// Ping/Pongは時刻値とサーバーTick、Disconnectは切断理由、RuntimeNetworkSettingsは同期設定を運びます。
// Pingの時刻値をPongで送り返すことで、クライアントは自分の時計だけで往復時間を測れます。
// 各Readは固定長との一致を確認し、一時変数へ読み終えてから呼び出し側の出力を更新します。

#include "ConnectionControlSerializer.h"

#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

#include <cmath>

namespace
{
    // 切断理由が通信可能な値か確認します。
    // ClientShutdownからKickedまでを許可し、切断なしや未定義の値を除外します。
    bool IsSerializableReason(DISCONNECT_REASON _reason)
    {
        return _reason >= DISCONNECT_REASON::CLIENT_SHUTDOWN
            && _reason <= DISCONNECT_REASON::KICKED;
    }
}

// Ping/Pongの本文を書き込みます。
// 時刻値とサーバーTickを一時バッファへ順に書き、出力先へ追加します。
bool ConnectionControlSerializer::WritePingPong(ByteWriter& _writer, const PingPongMessage& _message)
{
    ByteWriter temporaryWriter;
    if (!temporaryWriter.WriteUInt32(_message.m_timestampMilliseconds))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_serverTick))
    {
        return false;
    }
    return _writer.WriteBytes(temporaryWriter.GetBuffer());
}

// Ping/Pongの本文を読み取ります。
// 固定長を確認して時刻値とサーバーTickを復元し、全項目の読み取り成功時に出力を更新します。
bool ConnectionControlSerializer::ReadPingPong(std::span<const std::uint8_t> _payload, PingPongMessage& _message)
{
    // 不足だけでなく余分な末尾データも拒否します。別の形式を誤ってPing/Pongとして扱わないためです。
    if (_payload.size() != PING_PONG_PAYLOAD_SIZE)
    {
        return false;
    }

    ByteReader reader(_payload);
    PingPongMessage restored;
    if (!reader.ReadUInt32(restored.m_timestampMilliseconds))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_serverTick))
    {
        return false;
    }
    if (reader.GetRemainingSize() != 0)
    {
        return false;
    }

    _message = restored;
    return true;
}

// 実行中のネットワーク設定を書き込みます。
// 版・送信間隔・補間遅延・補正速度を検証し、一時バッファにまとめて出力先へ追加します。
bool ConnectionControlSerializer::WriteRuntimeNetworkSettings(
    ByteWriter& _writer,
    const RuntimeNetworkSettingsMessage& _message)
{
    // 設定の版や送信間隔の0、補正速度のNaN/無限大、対応範囲外の値を通信前に拒否します。
    if (_message.m_revision == 0
        || _message.m_snapshotIntervalTicks == 0
        || _message.m_remoteInterpolationDelayMilliseconds > 1000
        || !std::isfinite(_message.m_remoteCorrectionSpeed)
        || _message.m_remoteCorrectionSpeed < 0.0f
        || _message.m_remoteCorrectionSpeed > 10.0f)
    {
        return false;
    }

    ByteWriter temporaryWriter;
    if (!temporaryWriter.WriteUInt32(_message.m_revision))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_snapshotIntervalTicks))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_remoteInterpolationDelayMilliseconds))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_remoteCorrectionSpeed))
    {
        return false;
    }
    return _writer.WriteBytes(temporaryWriter.GetBuffer());
}

// 実行中のネットワーク設定を読み取ります。
// 固定長と各設定値の範囲を検証し、成功時だけ復元結果を出力へ反映します。
bool ConnectionControlSerializer::ReadRuntimeNetworkSettings(
    std::span<const std::uint8_t> _payload,
    RuntimeNetworkSettingsMessage& _message)
{
    if (_payload.size() != RUNTIME_NETWORK_SETTINGS_PAYLOAD_SIZE)
    {
        return false;
    }

    ByteReader reader(_payload);
    // まず一時領域へ読み、送信側と同じ設定範囲を検証してから実行中の設定として渡します。
    RuntimeNetworkSettingsMessage restored;
    if (!reader.ReadUInt32(restored.m_revision))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_snapshotIntervalTicks))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_remoteInterpolationDelayMilliseconds))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_remoteCorrectionSpeed))
    {
        return false;
    }
    if (reader.GetRemainingSize() != 0 || restored.m_revision == 0 || restored.m_snapshotIntervalTicks == 0 || restored.m_remoteInterpolationDelayMilliseconds > 1000 || !std::isfinite(restored.m_remoteCorrectionSpeed) || restored.m_remoteCorrectionSpeed < 0.0f || restored.m_remoteCorrectionSpeed > 10.0f)
    {
        return false;
    }

    _message = restored;
    return true;
}

// 切断通知の本文を書き込みます。
// 許可された切断理由かを確認し、理由を1バイトで出力先へ追加します。
bool ConnectionControlSerializer::WriteDisconnect(ByteWriter& _writer, const DisconnectMessage& _message)
{
    if (!IsSerializableReason(_message.m_reason))
    {
        return false;
    }

    ByteWriter temporaryWriter;
    if (!temporaryWriter.WriteUInt8(static_cast<std::uint8_t>(_message.m_reason)))
    {
        return false;
    }
    return _writer.WriteBytes(temporaryWriter.GetBuffer());
}

// 切断通知の本文を読み取ります。
// 本文が1バイトであることと理由の有効性を確認し、成功時だけ出力を更新します。
bool ConnectionControlSerializer::ReadDisconnect(std::span<const std::uint8_t> _payload, DisconnectMessage& _message)
{
    if (_payload.size() != DISCONNECT_PAYLOAD_SIZE)
    {
        return false;
    }

    ByteReader reader(_payload);
    std::uint8_t rawReason = 0;
    if (!reader.ReadUInt8(rawReason))
    {
        return false;
    }
    if (reader.GetRemainingSize() != 0)
    {
        return false;
    }

    // 1バイト読めても切断理由として有効とは限らないため、許可された理由かを確認します。
    const auto reason = static_cast<DISCONNECT_REASON>(rawReason);
    if (!IsSerializableReason(reason))
    {
        return false;
    }

    _message.m_reason = reason;
    return true;
}
