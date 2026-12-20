#include "SnapshotStream.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

#include "SnapshotSerializer.h"
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/Serializer/ReliableBundleSerializer.h"

namespace
{
    // 最終結果も同じ分割をReliableで送れるよう、包装に必要な6バイトを常に残します。
    constexpr std::size_t MAX_PART_SIZE = ReliableBundleSerializer::MAX_PAYLOAD_SIZE
        - ReliableBundleSerializer::ENTRY_OVERHEAD - 1;
    constexpr std::size_t MAX_BODY_SIZE = MAX_PART_SIZE - SnapshotStream::PART_HEADER_SIZE;

    bool IsValidInterest(const SnapshotInterest& _interest)
    {
        if (!std::isfinite(_interest.center.x))
        {
            return false;
        }
        if (!std::isfinite(_interest.center.y))
        {
            return false;
        }
        if (!std::isfinite(_interest.center.z))
        {
            return false;
        }
        if (!std::isfinite(_interest.radius))
        {
            return false;
        }
        if (!std::isfinite(_interest.hysteresis))
        {
            return false;
        }
        if (_interest.radius < 0.0f)
        {
            return false;
        }
        if (_interest.hysteresis < 0.0f)
        {
            return false;
        }
        return std::isfinite(_interest.radius + _interest.hysteresis);
    }

    WorldSnapshot MakeHeader(const WorldSnapshot& _snapshot)
    {
        WorldSnapshot header;
        header.m_tick = _snapshot.m_tick;
        header.m_matchRemainingMilliseconds = _snapshot.m_matchRemainingMilliseconds;
        header.m_isMatchStarted = _snapshot.m_isMatchStarted;
        header.m_isMatchEnded = _snapshot.m_isMatchEnded;
        header.m_isMatchPaused = _snapshot.m_isMatchPaused;
        header.m_matchInputEpoch = _snapshot.m_matchInputEpoch;
        return header;
    }

    bool HasSameHeader(const WorldSnapshot& _left, const WorldSnapshot& _right)
    {
        if (_left.m_tick != _right.m_tick)
        {
            return false;
        }
        if (_left.m_matchRemainingMilliseconds != _right.m_matchRemainingMilliseconds)
        {
            return false;
        }
        if (_left.m_isMatchStarted != _right.m_isMatchStarted)
        {
            return false;
        }
        if (_left.m_isMatchEnded != _right.m_isMatchEnded)
        {
            return false;
        }
        if (_left.m_isMatchPaused != _right.m_isMatchPaused)
        {
            return false;
        }
        return _left.m_matchInputEpoch == _right.m_matchInputEpoch;
    }

    bool HasSameInterest(const SnapshotInterest& _left, const SnapshotInterest& _right)
    {
        if (_left.center.x != _right.center.x)
        {
            return false;
        }
        if (_left.center.y != _right.center.y)
        {
            return false;
        }
        if (_left.center.z != _right.center.z)
        {
            return false;
        }
        if (_left.radius != _right.radius)
        {
            return false;
        }
        return _left.hysteresis == _right.hysteresis;
    }

    // 分割をまたいだID重複も拒否し、完成時の適用順によって状態が変わることを防ぎます。
    bool AddUniqueIds(
        const WorldSnapshot& _snapshot,
        std::unordered_set<ObjectId>& _objectIds,
        std::unordered_set<ClientId>& _clientIds)
    {
        for (const TransformSnapshot& transform : _snapshot.m_transforms)
        {
            if (!_objectIds.insert(transform.m_objectId).second)
            {
                return false;
            }
        }
        for (const PlayerStateSnapshot& player : _snapshot.m_players)
        {
            if (!_objectIds.insert(player.m_objectIdValue).second)
            {
                return false;
            }
            if (!_clientIds.insert(player.m_clientIdValue).second)
            {
                return false;
            }
        }
        return true;
    }

    bool WritePartHeader(
        ByteWriter& _writer,
        std::uint16_t _index,
        std::uint16_t _count,
        const SnapshotInterest& _interest)
    {
        if (!_writer.WriteUInt16(_index))
        {
            return false;
        }
        if (!_writer.WriteUInt16(_count))
        {
            return false;
        }
        if (!_writer.WriteFloat(_interest.center.x))
        {
            return false;
        }
        if (!_writer.WriteFloat(_interest.center.y))
        {
            return false;
        }
        if (!_writer.WriteFloat(_interest.center.z))
        {
            return false;
        }
        if (!_writer.WriteFloat(_interest.radius))
        {
            return false;
        }
        return _writer.WriteFloat(_interest.hysteresis);
    }

    bool ReadPart(
        std::span<const std::uint8_t> _payload,
        std::uint16_t& _index,
        std::uint16_t& _count,
        SnapshotInterest& _interest,
        WorldSnapshot& _snapshot)
    {
        if (_payload.size() > MAX_PART_SIZE)
        {
            return false;
        }
        ByteReader reader(_payload);
        if (!reader.ReadUInt16(_index))
        {
            return false;
        }
        if (!reader.ReadUInt16(_count))
        {
            return false;
        }
        // 分割一覧を確保する前に、相手が指定した件数を検証します。
        if (_count == 0)
        {
            return false;
        }
        if (_count > SnapshotStream::MAX_PART_COUNT)
        {
            return false;
        }
        if (_index >= _count)
        {
            return false;
        }
        if (!reader.ReadFloat(_interest.center.x))
        {
            return false;
        }
        if (!reader.ReadFloat(_interest.center.y))
        {
            return false;
        }
        if (!reader.ReadFloat(_interest.center.z))
        {
            return false;
        }
        if (!reader.ReadFloat(_interest.radius))
        {
            return false;
        }
        if (!reader.ReadFloat(_interest.hysteresis))
        {
            return false;
        }
        if (!IsValidInterest(_interest))
        {
            return false;
        }
        if (!SnapshotSerializer::Read(reader, _snapshot))
        {
            return false;
        }
        // 空の世界は1分割だけで表現します。無内容の分割による領域占有を受け付けません。
        if (_count > 1)
        {
            if (_snapshot.m_transforms.empty())
            {
                if (_snapshot.m_players.empty())
                {
                    return false;
                }
            }
        }
        return true;
    }
}

bool SnapshotStream::Write(
    const WorldSnapshot& _snapshot,
    const SnapshotInterest& _interest,
    Packets& _packets)
{
    if (!IsValidInterest(_interest))
    {
        return false;
    }
    if (_snapshot.m_transforms.size() > MAX_PART_COUNT * std::size_t{SnapshotSerializer::MAX_TRANSFORM_COUNT})
    {
        return false;
    }
    if (_snapshot.m_players.size() > MAX_PART_COUNT * std::size_t{SnapshotSerializer::MAX_PLAYER_STATE_COUNT})
    {
        return false;
    }
    std::unordered_set<ObjectId> objectIds;
    std::unordered_set<ClientId> clientIds;
    if (!AddUniqueIds(_snapshot, objectIds, clientIds))
    {
        return false;
    }

    Packets bodies;
    std::size_t transformIndex = 0;
    std::size_t playerIndex = 0;
    // 一般オブジェクト、プレイヤーの順に詰め、各本文を既存の検証付きSerializerへ渡します。
    do
    {
        if (bodies.size() >= MAX_PART_COUNT)
        {
            return false;
        }
        WorldSnapshot part = MakeHeader(_snapshot);
        std::size_t remaining = MAX_BODY_SIZE - SnapshotSerializer::SNAPSHOT_HEADER_SIZE;
        while (transformIndex < _snapshot.m_transforms.size())
        {
            if (remaining < SnapshotSerializer::TRANSFORM_ENTRY_SIZE)
            {
                break;
            }
            part.m_transforms.push_back(_snapshot.m_transforms[transformIndex]);
            ++transformIndex;
            remaining -= SnapshotSerializer::TRANSFORM_ENTRY_SIZE;
        }
        while (playerIndex < _snapshot.m_players.size())
        {
            if (remaining < SnapshotSerializer::PLAYER_STATE_ENTRY_SIZE)
            {
                break;
            }
            if (part.m_players.size() >= SnapshotSerializer::MAX_PLAYER_STATE_COUNT)
            {
                break;
            }
            part.m_players.push_back(_snapshot.m_players[playerIndex]);
            ++playerIndex;
            remaining -= SnapshotSerializer::PLAYER_STATE_ENTRY_SIZE;
        }
        ByteWriter bodyWriter;
        if (!SnapshotSerializer::Write(bodyWriter, part))
        {
            return false;
        }
        bodies.push_back(bodyWriter.GetBuffer());
    } while (transformIndex < _snapshot.m_transforms.size() || playerIndex < _snapshot.m_players.size());

    Packets completedPackets;
    completedPackets.reserve(bodies.size());
    for (std::size_t index = 0; index < bodies.size(); ++index)
    {
        ByteWriter writer;
        if (!WritePartHeader(writer, static_cast<std::uint16_t>(index),
            static_cast<std::uint16_t>(bodies.size()), _interest))
        {
            return false;
        }
        if (!writer.WriteBytes(bodies[index]))
        {
            return false;
        }
        completedPackets.push_back(writer.GetBuffer());
    }
    _packets = std::move(completedPackets);
    return true;
}

SNAPSHOT_RECEIVE_RESULT SnapshotAssembler::Push(
    std::span<const std::uint8_t> _payload,
    WorldSnapshot& _snapshot,
    SnapshotInterest& _interest)
{
    Expire();
    std::uint16_t index = 0;
    std::uint16_t count = 0;
    SnapshotInterest interest;
    WorldSnapshot part;
    if (!ReadPart(_payload, index, count, interest, part))
    {
        return SNAPSHOT_RECEIVE_RESULT::REJECTED;
    }
    if (isCompleted)
    {
        if (part.m_tick <= lastCompletedTick)
        {
            return SNAPSHOT_RECEIVE_RESULT::REJECTED;
        }
    }

    auto pendingIt = pendingSnapshots.find(part.m_tick);
    if (pendingIt == pendingSnapshots.end())
    {
        if (pendingSnapshots.size() >= MAX_PENDING_SNAPSHOTS)
        {
            // 遅れて届いた古いTickのために新しい組立途中の状態を破棄しません。
            if (part.m_tick < pendingSnapshots.begin()->first)
            {
                return SNAPSHOT_RECEIVE_RESULT::REJECTED;
            }
            pendingSnapshots.erase(pendingSnapshots.begin());
        }
        PendingSnapshot pending;
        pending.header = MakeHeader(part);
        pending.interest = interest;
        pending.parts.resize(count);
        pending.startedAt = std::chrono::steady_clock::now();
        pendingIt = pendingSnapshots.emplace(part.m_tick, std::move(pending)).first;
    }
    PendingSnapshot& pending = pendingIt->second;
    if (pending.parts.size() != count)
    {
        return SNAPSHOT_RECEIVE_RESULT::REJECTED;
    }
    if (!HasSameHeader(pending.header, part))
    {
        return SNAPSHOT_RECEIVE_RESULT::REJECTED;
    }
    if (!HasSameInterest(pending.interest, interest))
    {
        return SNAPSHOT_RECEIVE_RESULT::REJECTED;
    }
    std::vector<std::uint8_t>& stored = pending.parts[index];
    if (!stored.empty())
    {
        // 同一分割の再送は数え直さず、内容の違う同番号は既存状態を上書きさせません。
        if (!std::equal(stored.begin(), stored.end(), _payload.begin(), _payload.end()))
        {
            return SNAPSHOT_RECEIVE_RESULT::REJECTED;
        }
        return SNAPSHOT_RECEIVE_RESULT::PENDING;
    }
    stored.assign(_payload.begin(), _payload.end());
    ++pending.receivedCount;
    if (pending.receivedCount < count)
    {
        return SNAPSHOT_RECEIVE_RESULT::PENDING;
    }

    WorldSnapshot completed = pending.header;
    std::unordered_set<ObjectId> objectIds;
    std::unordered_set<ClientId> clientIds;
    for (const std::vector<std::uint8_t>& packet : pending.parts)
    {
        ByteReader reader(std::span<const std::uint8_t>(packet).subspan(SnapshotStream::PART_HEADER_SIZE));
        WorldSnapshot decoded;
        if (!SnapshotSerializer::Read(reader, decoded))
        {
            pendingSnapshots.erase(pendingIt);
            return SNAPSHOT_RECEIVE_RESULT::REJECTED;
        }
        if (!AddUniqueIds(decoded, objectIds, clientIds))
        {
            pendingSnapshots.erase(pendingIt);
            return SNAPSHOT_RECEIVE_RESULT::REJECTED;
        }
        completed.m_transforms.insert(completed.m_transforms.end(), decoded.m_transforms.begin(), decoded.m_transforms.end());
        completed.m_players.insert(completed.m_players.end(), decoded.m_players.begin(), decoded.m_players.end());
    }

    // 全体の重複検証まで終えてから公開し、このTick以前の未完成受信もまとめて破棄します。
    _snapshot = std::move(completed);
    _interest = pending.interest;
    lastCompletedTick = _snapshot.m_tick;
    isCompleted = true;
    pendingSnapshots.erase(pendingSnapshots.begin(), pendingSnapshots.upper_bound(lastCompletedTick));
    return SNAPSHOT_RECEIVE_RESULT::COMPLETE;
}

void SnapshotAssembler::Reset()
{
    pendingSnapshots.clear();
    lastCompletedTick = 0;
    isCompleted = false;
}

void SnapshotAssembler::Expire()
{
    const auto now = std::chrono::steady_clock::now();
    for (auto pendingIt = pendingSnapshots.begin(); pendingIt != pendingSnapshots.end();)
    {
        auto timeout = std::chrono::seconds{1};
        if (pendingIt->second.header.m_isMatchEnded)
        {
            // 結果の再送待ちはサーバーの最大待機期限に合わせ、通常更新の短い期限で捨てません。
            timeout = std::chrono::seconds{30};
        }
        if (now - pendingIt->second.startedAt >= timeout)
        {
            pendingIt = pendingSnapshots.erase(pendingIt);
        }
        else
        {
            ++pendingIt;
        }
    }
}
