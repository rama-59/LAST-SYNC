#include "CombatEventSerializer.h"

#include <cmath>

#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

namespace
{
    // ダメージ通知が通信可能な値か確認します。
    // 攻撃者・被害者ID、命中位置の有限性、ダメージ量が正であることを検証します。
    bool IsValidMessage(const DamageAppliedMessage& _message)
    {
        return IsValidClientId(_message.m_attackerClientId)
            && IsValidClientId(_message.m_victimClientId)
            && std::isfinite(_message.m_hitPosition.x)
            && std::isfinite(_message.m_hitPosition.y)
            && std::isfinite(_message.m_hitPosition.z)
            && _message.m_damage > 0;
    }
}

// ダメージ適用通知を書き込みます。
// 通知内容を検証し、Tick・攻撃者・被害者・命中位置・ダメージ量を一時バッファから追加します。
bool CombatEventSerializer::Write(
    ByteWriter& _writer,
    const DamageAppliedMessage& _message)
{
    if (!IsValidMessage(_message))
    {
        return false;
    }

    // 検証済みの通知を一時領域へ書き、全項目が揃った場合だけ送信本文へ追加します。
    ByteWriter temporaryWriter;
    if (!temporaryWriter.WriteUInt32(_message.m_serverTick))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_attackerClientId))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_victimClientId))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_hitPosition.x))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_hitPosition.y))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_hitPosition.z))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt16(_message.m_damage))
    {
        return false;
    }

    return _writer.WriteBytes(temporaryWriter.GetBuffer());
}

// ダメージ適用通知を読み取ります。
// 固定長の本文から各項目を復元し、ID・命中位置・ダメージ量の検証成功時に出力を更新します。
bool CombatEventSerializer::Read(
    std::span<const std::uint8_t> _payload,
    DamageAppliedMessage& _message)
{
    if (_payload.size() != DAMAGE_APPLIED_PAYLOAD_SIZE)
    {
        return false;
    }

    // 固定長の確認後、一時オブジェクトへ復元して内容の整合性を検証します。
    ByteReader reader(_payload);
    DamageAppliedMessage restored;
    if (!reader.ReadUInt32(restored.m_serverTick))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_attackerClientId))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_victimClientId))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_hitPosition.x))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_hitPosition.y))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_hitPosition.z))
    {
        return false;
    }
    if (!reader.ReadUInt16(restored.m_damage))
    {
        return false;
    }
    if (!IsValidMessage(restored))
    {
        return false;
    }

    _message = restored;
    return true;
}

namespace
{
    // 撃破通知のIDと原因の整合性を確認します。
    // 武器では別人の撃破者IDを要求し、自滅・環境死では撃破者が未指定であることを検証します。
    bool IsValidMessage(const PlayerKilledMessage& _message)
    {
        if (!IsValidClientId(_message.m_victimClientId))
        {
            return false;
        }
        // 武器による撃破だけが撃破者を持ち、自分自身を撃破者にはしません。
        if (_message.m_reason == PLAYER_KILL_REASON::WEAPON)
        {
            return IsValidClientId(_message.m_killerClientId)
                && _message.m_killerClientId != _message.m_victimClientId;
        }
        return _message.m_reason == PLAYER_KILL_REASON::SELF_OR_WORLD
            && _message.m_killerClientId == INVALID_CLIENT_ID;
    }
}

// 撃破通知を書き込みます。
// IDと原因の整合性を検証し、Tick・撃破者・被害者・原因を一時バッファから追加します。
bool CombatEventSerializer::Write(
    ByteWriter& _writer,
    const PlayerKilledMessage& _message)
{
    if (!IsValidMessage(_message))
    {
        return false;
    }

    // 検証済みの通知を一時領域へ書き、全項目が揃った場合だけ送信本文へ追加します。
    ByteWriter temporaryWriter;
    if (!temporaryWriter.WriteUInt32(_message.m_serverTick))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_killerClientId))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_victimClientId))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt8(static_cast<std::uint8_t>(_message.m_reason)))
    {
        return false;
    }

    return _writer.WriteBytes(temporaryWriter.GetBuffer());
}

// 撃破通知を読み取ります。
// 固定長と原因の範囲を確認し、IDとの整合性まで検証してから出力を更新します。
bool CombatEventSerializer::Read(
    std::span<const std::uint8_t> _payload,
    PlayerKilledMessage& _message)
{
    if (_payload.size() != PLAYER_KILLED_PAYLOAD_SIZE)
    {
        return false;
    }

    // 固定長の確認後、一時オブジェクトへ復元して内容の整合性を検証します。
    ByteReader reader(_payload);
    PlayerKilledMessage restored;
    std::uint8_t reason = 0;
    if (!reader.ReadUInt32(restored.m_serverTick))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_killerClientId))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_victimClientId))
    {
        return false;
    }
    if (!reader.ReadUInt8(reason))
    {
        return false;
    }
    if (reason > static_cast<std::uint8_t>(PLAYER_KILL_REASON::SELF_OR_WORLD))
    {
        return false;
    }
    // 原因の値が範囲内でも、撃破者・被害者の組み合わせが原因と一致するかを追加で確認します。
    restored.m_reason = static_cast<PLAYER_KILL_REASON>(reason);
    if (!IsValidMessage(restored))
    {
        return false;
    }

    _message = restored;
    return true;
}
