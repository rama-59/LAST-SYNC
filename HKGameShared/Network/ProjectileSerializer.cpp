#include "ProjectileSerializer.h"

#include <cmath>

#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

namespace
{
    // 実弾生成通知が通信可能な値か確認します。
    // IDと各数値の有限性、方向の長さがほぼ1であること、速度と寿命が正であることを検証します。
    bool IsValidMessage(const ProjectileSpawnMessage& _message)
    {
        // 方向ベクトルがほぼ単位長か確認し、速度を別値として扱う通信形式との整合を保ちます。
        const float directionLengthSquared = _message.m_direction.LengthSquared();
        return IsValidObjectId(_message.m_projectileObjectId)
            && IsValidClientId(_message.m_shooterClientId)
            && std::isfinite(_message.m_position.x)
            && std::isfinite(_message.m_position.y)
            && std::isfinite(_message.m_position.z)
            && std::isfinite(_message.m_direction.x)
            && std::isfinite(_message.m_direction.y)
            && std::isfinite(_message.m_direction.z)
            && std::isfinite(_message.m_speed)
            && std::isfinite(_message.m_lifetimeSeconds)
            && std::abs(directionLengthSquared - 1.0f) <= 0.01f
            && _message.m_speed > 0.0f
            && _message.m_lifetimeSeconds > 0.0f;
    }
}

// 実弾生成通知を書き込みます。
// 生成情報を検証し、ID・Tick・位置・方向・速度・寿命を一時バッファから追加します。
bool ProjectileSerializer::Write(
    ByteWriter& _writer,
    const ProjectileSpawnMessage& _message)
{
    if (!IsValidMessage(_message))
    {
        return false;
    }

    // 生成情報を一時領域へまとめ、途中までの弾情報が送信本文に残ることを防ぎます。
    ByteWriter temporaryWriter;
    if (!temporaryWriter.WriteUInt32(_message.m_projectileObjectId))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_shooterClientId))
    {
        return false;
    }
    if (!temporaryWriter.WriteUInt32(_message.m_spawnTick))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_position.x))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_position.y))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_position.z))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_direction.x))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_direction.y))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_direction.z))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_speed))
    {
        return false;
    }
    if (!temporaryWriter.WriteFloat(_message.m_lifetimeSeconds))
    {
        return false;
    }

    return _writer.WriteBytes(temporaryWriter.GetBuffer());
}

// 実弾生成通知を読み取ります。
// 固定長の本文から生成情報を復元し、IDや方向・速度・寿命の検証成功時に出力を更新します。
bool ProjectileSerializer::Read(
    std::span<const std::uint8_t> _payload,
    ProjectileSpawnMessage& _message)
{
    if (_payload.size() != SPAWN_PAYLOAD_SIZE)
    {
        return false;
    }

    // 固定長の確認後に一時オブジェクトへ読み込み、検証完了まで呼び出し側の出力を保持します。
    ByteReader reader(_payload);
    ProjectileSpawnMessage restored;
    if (!reader.ReadUInt32(restored.m_projectileObjectId))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_shooterClientId))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_spawnTick))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_position.x))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_position.y))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_position.z))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_direction.x))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_direction.y))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_direction.z))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_speed))
    {
        return false;
    }
    if (!reader.ReadFloat(restored.m_lifetimeSeconds))
    {
        return false;
    }
    // 読み取り成功だけでなく、ID・方向・速度・寿命がゲーム内で使える値かも確認します。
    if (!IsValidMessage(restored))
    {
        return false;
    }

    _message = restored;
    return true;
}

// 実弾命中通知を書き込みます。
// 弾ID・命中位置・対象種別を検証し、その順序で出力先へ書き込みます。
bool ProjectileSerializer::Write(
    ByteWriter& _writer,
    const ProjectileImpactMessage& _message)
{
    if (!IsValidObjectId(_message.m_projectileObjectId)
        || !std::isfinite(_message.m_hitPosition.x)
        || !std::isfinite(_message.m_hitPosition.y)
        || !std::isfinite(_message.m_hitPosition.z)
        || _message.m_kind > PROJECTILE_IMPACT_KIND::PLAYER)
    {
        return false;
    }

    // 弾の識別子と確定した命中位置・対象種別を、この順序で通知本文へ並べます。
    if (!_writer.WriteUInt32(_message.m_projectileObjectId))
    {
        return false;
    }
    if (!_writer.WriteFloat(_message.m_hitPosition.x))
    {
        return false;
    }
    if (!_writer.WriteFloat(_message.m_hitPosition.y))
    {
        return false;
    }
    if (!_writer.WriteFloat(_message.m_hitPosition.z))
    {
        return false;
    }
    return _writer.WriteUInt8(static_cast<std::uint8_t>(_message.m_kind));
}

// 実弾命中通知を読み取ります。
// 固定長と弾ID・命中位置・対象種別を検証し、成功時だけ復元結果を出力します。
bool ProjectileSerializer::Read(
    std::span<const std::uint8_t> _payload,
    ProjectileImpactMessage& _message)
{
    if (_payload.size() != IMPACT_PAYLOAD_SIZE)
    {
        return false;
    }

    // 固定長の確認後に一時オブジェクトへ読み込み、検証完了まで呼び出し側の出力を保持します。
    ByteReader reader(_payload);
    ProjectileImpactMessage restored;
    std::uint8_t kind = 0;
    if (!reader.ReadUInt32(restored.m_projectileObjectId))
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
    if (!reader.ReadUInt8(kind))
    {
        return false;
    }
    if (kind > static_cast<std::uint8_t>(PROJECTILE_IMPACT_KIND::PLAYER) || reader.GetRemainingSize() != 0 || !IsValidObjectId(restored.m_projectileObjectId) || !std::isfinite(restored.m_hitPosition.x) || !std::isfinite(restored.m_hitPosition.y) || !std::isfinite(restored.m_hitPosition.z))
    {
        return false;
    }

    // 対象種別の範囲と位置の有限性まで確認できたため、復元結果を確定します。
    restored.m_kind = static_cast<PROJECTILE_IMPACT_KIND>(kind);
    _message = restored;
    return true;
}

namespace
{
    bool IsValidTrace(const ShotTraceMessage& message)
    {
        if (!IsValidObjectId(message.m_shotId))
        {
            return false;
        }
        if (!IsValidClientId(message.m_shooterClientId))
        {
            return false;
        }
        for (float value : {message.m_origin.x, message.m_origin.y, message.m_origin.z,
                            message.m_endpoint.x, message.m_endpoint.y, message.m_endpoint.z})
        {
            if (!std::isfinite(value))
            {
                return false;
            }
        }
        if (static_cast<std::uint8_t>(message.m_kind) > 2)
        {
            return false;
        }
        // 異常な通知で巨大な描画物を作らない。浮動小数点の丸めだけ許容する。
        const Vector3 displacement = message.m_origin - message.m_endpoint;
        const float distance = displacement.Length();
        if (!std::isfinite(distance))
        {
            return false;
        }
        return distance <= 300.01f;
    }
}

bool ShotTraceSerializer::Write(ByteWriter& writer, const ShotTraceMessage& message)
{
    if (!IsValidTrace(message))
    {
        return false;
    }
    ByteWriter buffer;
    if (!buffer.WriteUInt32(message.m_shotId))
    {
        return false;
    }
    if (!buffer.WriteUInt32(message.m_shooterClientId))
    {
        return false;
    }
    if (!buffer.WriteUInt32(message.m_fireTick))
    {
        return false;
    }
    for (float value : {message.m_origin.x, message.m_origin.y, message.m_origin.z,
                        message.m_endpoint.x, message.m_endpoint.y, message.m_endpoint.z})
    {
        if (!buffer.WriteFloat(value))
        {
            return false;
        }
    }
    if (!buffer.WriteUInt8(static_cast<std::uint8_t>(message.m_kind)))
    {
        return false;
    }
    return writer.WriteBytes(buffer.GetBuffer());
}

bool ShotTraceSerializer::Read(std::span<const std::uint8_t> payload, ShotTraceMessage& message)
{
    if (payload.size() != PAYLOAD_SIZE)
    {
        return false;
    }
    ByteReader reader(payload);
    ShotTraceMessage restored;
    std::uint8_t kind = 0;
    if (!reader.ReadUInt32(restored.m_shotId))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_shooterClientId))
    {
        return false;
    }
    if (!reader.ReadUInt32(restored.m_fireTick))
    {
        return false;
    }
    for (float* value : {&restored.m_origin.x, &restored.m_origin.y, &restored.m_origin.z,
                         &restored.m_endpoint.x, &restored.m_endpoint.y, &restored.m_endpoint.z})
    {
        if (!reader.ReadFloat(*value))
        {
            return false;
        }
    }
    if (!reader.ReadUInt8(kind))
    {
        return false;
    }
    restored.m_kind = static_cast<SHOT_HIT_KIND>(kind);
    if (!IsValidTrace(restored))
    {
        return false;
    }
    message = restored;
    return true;
}
