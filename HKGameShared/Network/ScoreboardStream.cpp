#include "ScoreboardStream.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

#include "12-Network/Packet/PacketHeaderSerializer.h"
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

namespace
{
    constexpr std::size_t MAX_SCORES_PER_PART =
        (PacketHeaderSerializer::MAX_PAYLOAD_SIZE - ScoreboardStream::PART_HEADER_SIZE)
        / ScoreboardStream::SCORE_ENTRY_SIZE;

    struct DecodedPart
    {
        std::uint32_t tick = 0;
        std::uint16_t index = 0;
        std::uint16_t count = 0;
        std::vector<PlayerScore> scores;
    };

    bool ReadPart(std::span<const std::uint8_t> _payload, DecodedPart& _part)
    {
        if (_payload.size() > PacketHeaderSerializer::MAX_PAYLOAD_SIZE)
        {
            return false;
        }
        ByteReader reader(_payload);
        if (!reader.ReadUInt32(_part.tick))
        {
            return false;
        }
        if (!reader.ReadUInt16(_part.index))
        {
            return false;
        }
        if (!reader.ReadUInt16(_part.count))
        {
            return false;
        }
        std::uint16_t entryCount = 0;
        if (!reader.ReadUInt16(entryCount))
        {
            return false;
        }

        // 配列確保前に件数・番号・本文長を検証し、不正な入力で受信領域を増やしません。
        if (_part.count == 0)
        {
            return false;
        }
        if (_part.count > ScoreboardStream::MAX_PART_COUNT)
        {
            return false;
        }
        if (_part.index >= _part.count)
        {
            return false;
        }
        if (entryCount > MAX_SCORES_PER_PART)
        {
            return false;
        }
        if (reader.GetRemainingSize() != entryCount * ScoreboardStream::SCORE_ENTRY_SIZE)
        {
            return false;
        }
        if (_part.count > 1)
        {
            if (entryCount == 0)
            {
                // 空の一覧は1パケットで表現し、空分割による受信領域の占有を拒否します。
                return false;
            }
        }

        std::unordered_set<ClientId> clientIds;
        _part.scores.reserve(entryCount);
        for (std::uint16_t index = 0; index < entryCount; ++index)
        {
            PlayerScore score;
            if (!reader.ReadUInt32(score.clientId))
            {
                return false;
            }
            if (!IsValidClientId(score.clientId))
            {
                return false;
            }
            if (!clientIds.insert(score.clientId).second)
            {
                return false;
            }
            if (!reader.ReadUInt16(score.kills))
            {
                return false;
            }
            if (!reader.ReadUInt16(score.deaths))
            {
                return false;
            }
            std::uint8_t winnerFlag = 0;
            if (!reader.ReadUInt8(winnerFlag))
            {
                return false;
            }
            if (winnerFlag > 1)
            {
                return false;
            }
            score.isWinner = winnerFlag == 1;
            _part.scores.push_back(score);
        }
        return true;
    }

    bool WritePart(
        std::uint32_t _tick,
        std::uint16_t _index,
        std::uint16_t _count,
        std::span<const PlayerScore> _scores,
        std::vector<std::uint8_t>& _packet)
    {
        ByteWriter writer;
        if (!writer.WriteUInt32(_tick))
        {
            return false;
        }
        if (!writer.WriteUInt16(_index))
        {
            return false;
        }
        if (!writer.WriteUInt16(_count))
        {
            return false;
        }
        if (!writer.WriteUInt16(static_cast<std::uint16_t>(_scores.size())))
        {
            return false;
        }
        for (const PlayerScore& score : _scores)
        {
            if (!writer.WriteUInt32(score.clientId))
            {
                return false;
            }
            if (!writer.WriteUInt16(score.kills))
            {
                return false;
            }
            if (!writer.WriteUInt16(score.deaths))
            {
                return false;
            }
            if (!writer.WriteBool(score.isWinner))
            {
                return false;
            }
        }
        _packet = writer.GetBuffer();
        return true;
    }
}

bool ScoreboardStream::Write(
    std::uint32_t _tick,
    const std::vector<PlayerScore>& _scores,
    Packets& _packets)
{
    // 人数設定とは独立した通信資源の上限を確認してから、全体のID重複を検証します。
    if (_scores.size() > MAX_PART_COUNT * MAX_SCORES_PER_PART)
    {
        return false;
    }
    std::unordered_set<ClientId> clientIds;
    clientIds.reserve(_scores.size());
    for (const PlayerScore& score : _scores)
    {
        if (!IsValidClientId(score.clientId))
        {
            return false;
        }
        if (!clientIds.insert(score.clientId).second)
        {
            return false;
        }
    }

    const std::size_t partCount = (std::max)(std::size_t{1},
        (_scores.size() + MAX_SCORES_PER_PART - 1) / MAX_SCORES_PER_PART);
    Packets completedPackets;
    completedPackets.reserve(partCount);
    const std::span<const PlayerScore> scores(_scores);
    for (std::size_t index = 0; index < partCount; ++index)
    {
        const std::size_t firstEntry = index * MAX_SCORES_PER_PART;
        const std::size_t entryCount = (std::min)(MAX_SCORES_PER_PART, scores.size() - firstEntry);
        std::vector<std::uint8_t> packet;
        if (!WritePart(_tick, static_cast<std::uint16_t>(index), static_cast<std::uint16_t>(partCount),
            scores.subspan(firstEntry, entryCount), packet))
        {
            return false;
        }
        completedPackets.push_back(std::move(packet));
    }

    _packets = std::move(completedPackets);
    return true;
}

bool ScoreboardAssembler::Push(
    std::span<const std::uint8_t> _payload,
    std::vector<PlayerScore>& _scores)
{
    Expire();
    DecodedPart part;
    if (!ReadPart(_payload, part))
    {
        return false;
    }
    if (isCompleted)
    {
        if (part.tick <= lastCompletedTick)
        {
            return false;
        }
    }

    auto pendingIt = pendingScoreboards.find(part.tick);
    if (pendingIt == pendingScoreboards.end())
    {
        if (pendingScoreboards.size() >= MAX_PENDING_SCOREBOARDS)
        {
            // 古い遅延パケットのために、新しい一覧の組立を追い出さないようにします。
            if (part.tick < pendingScoreboards.begin()->first)
            {
                return false;
            }
            pendingScoreboards.erase(pendingScoreboards.begin());
        }
        PendingScoreboard pending;
        pending.parts.resize(part.count);
        pending.startedAt = std::chrono::steady_clock::now();
        pendingIt = pendingScoreboards.emplace(part.tick, std::move(pending)).first;
    }

    PendingScoreboard& pending = pendingIt->second;
    if (pending.parts.size() != part.count)
    {
        return false;
    }
    std::vector<std::uint8_t>& stored = pending.parts[part.index];
    if (!stored.empty())
    {
        // 同一再送は受信数を増やさず、内容が違う同番号も既存の内容を上書きさせません。
        if (!std::equal(stored.begin(), stored.end(), _payload.begin(), _payload.end()))
        {
            return false;
        }
        return false;
    }
    stored.assign(_payload.begin(), _payload.end());
    ++pending.receivedCount;
    if (pending.receivedCount < part.count)
    {
        return false;
    }

    std::vector<PlayerScore> completedScores;
    std::unordered_set<ClientId> clientIds;
    for (const std::vector<std::uint8_t>& packet : pending.parts)
    {
        DecodedPart decoded;
        if (!ReadPart(packet, decoded))
        {
            pendingScoreboards.erase(pendingIt);
            return false;
        }
        for (const PlayerScore& score : decoded.scores)
        {
            // 別パケット間でも同じ参加者を重複させず、表示順による戦績の変化を防ぎます。
            if (!clientIds.insert(score.clientId).second)
            {
                pendingScoreboards.erase(pendingIt);
                return false;
            }
            completedScores.push_back(score);
        }
    }

    _scores = std::move(completedScores);
    lastCompletedTick = part.tick;
    isCompleted = true;
    pendingScoreboards.erase(pendingScoreboards.begin(), pendingScoreboards.upper_bound(lastCompletedTick));
    return true;
}

void ScoreboardAssembler::Reset()
{
    pendingScoreboards.clear();
    lastCompletedTick = 0;
    isCompleted = false;
}

void ScoreboardAssembler::Expire()
{
    const auto now = std::chrono::steady_clock::now();
    for (auto pendingIt = pendingScoreboards.begin(); pendingIt != pendingScoreboards.end();)
    {
        // 再送しない一覧は2秒で組立を打ち切り、後続の新しい全体更新で回復します。
        if (now - pendingIt->second.startedAt >= std::chrono::seconds{2})
        {
            pendingIt = pendingScoreboards.erase(pendingIt);
        }
        else
        {
            ++pendingIt;
        }
    }
}
