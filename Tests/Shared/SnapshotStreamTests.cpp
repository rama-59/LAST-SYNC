#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

#include "HKGameShared/Network/SnapshotStream.h"
#include "HKGameShared/Network/SnapshotSerializer.h"
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/Serializer/ReliableBundleSerializer.h"

namespace
{
    void Require(bool _isValid, const char* _message)
    {
        if (!_isValid)
        {
            throw std::runtime_error(_message);
        }
    }

    WorldSnapshot MakeSnapshot(std::size_t _playerCount, std::uint32_t _tick = 100)
    {
        WorldSnapshot snapshot;
        snapshot.m_tick = _tick;
        snapshot.m_isMatchStarted = true;
        snapshot.m_matchRemainingMilliseconds = 20000;
        snapshot.m_matchInputEpoch = 3;
        for (std::size_t index = 0; index < _playerCount; ++index)
        {
            PlayerStateSnapshot player;
            player.m_clientIdValue = static_cast<ClientId>(index + 2);
            player.m_objectIdValue = static_cast<ObjectId>(index + 1);
            player.m_position = {static_cast<float>(index), 2.0f, -3.0f};
            player.m_lastProcessedCommandSequence = static_cast<std::uint32_t>(index + 50);
            player.m_isCrouching = index % 3 == 1;
            player.m_crouchStep = index % 13;
            player.m_isSprinting = index % 3 == 2;
            snapshot.m_players.push_back(player);
        }
        return snapshot;
    }

    SnapshotStream::Packets Encode(const WorldSnapshot& _snapshot)
    {
        SnapshotStream::Packets packets;
        const SnapshotInterest interest{{1.0f, 2.0f, 3.0f}, 80.0f, 20.0f};
        Require(SnapshotStream::Write(_snapshot, interest, packets), "snapshot encode failed");
        return packets;
    }

    void ReplaceUInt16(std::vector<std::uint8_t>& _packet, std::size_t _offset, std::uint16_t _number)
    {
        _packet[_offset] = static_cast<std::uint8_t>(_number >> 8);
        _packet[_offset + 1] = static_cast<std::uint8_t>(_number);
    }

    void ReplaceFloat(std::vector<std::uint8_t>& _packet, std::size_t _offset, float _number)
    {
        ByteWriter writer;
        writer.WriteFloat(_number);
        std::copy(writer.GetBuffer().begin(), writer.GetBuffer().end(), _packet.begin() + _offset);
    }

    void TestRoundTrips()
    {
        for (std::size_t count : {0, 1, 20, 21, 100, 1000})
        {
            WorldSnapshot source = MakeSnapshot(count);
            SnapshotStream::Packets packets = Encode(source);
            SnapshotAssembler assembler;
            WorldSnapshot restored;
            restored.m_tick = 9999;
            SnapshotInterest interest;
            for (std::size_t remaining = packets.size(); remaining > 0; --remaining)
            {
                const std::size_t index = remaining - 1;
                Require(packets[index].size() <= 1194, "part exceeds Reliable payload allowance");
                const auto result = assembler.Push(packets[index], restored, interest);
                if (index == 0)
                {
                    Require(result == SNAPSHOT_RECEIVE_RESULT::COMPLETE, "reversed parts did not complete");
                }
                else
                {
                    Require(result == SNAPSHOT_RECEIVE_RESULT::PENDING, "partial snapshot exposed");
                    Require(restored.m_tick == 9999, "pending output mutated");
                    Require(assembler.Push(packets[index], restored, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
                        "matching duplicate rejected");
                }
            }
            Require(restored.m_players.size() == count, "roundtrip player count mismatch");
            Require(restored.m_tick == source.m_tick, "roundtrip tick mismatch");
            Require(interest.radius == 80.0f, "interest radius lost");
            Require(interest.hysteresis == 20.0f, "interest hysteresis lost");
            Require(interest.center.z == 3.0f, "interest center lost");
            for (std::size_t index = 0; index < count; ++index)
            {
                Require(restored.m_players[index].m_crouchStep == source.m_players[index].m_crouchStep
                    && restored.m_players[index].m_isCrouching == source.m_players[index].m_isCrouching
                    && restored.m_players[index].m_isSprinting == source.m_players[index].m_isSprinting, "posture mismatch");
                Require(restored.m_players[index].m_clientIdValue == source.m_players[index].m_clientIdValue,
                    "player identity changed");
                Require(restored.m_players[index].m_position.x == source.m_players[index].m_position.x,
                    "player position changed");
                Require(restored.m_players[index].m_lastProcessedCommandSequence == index + 50,
                    "prediction input acknowledgement changed");
            }
            Require(assembler.Push(packets.front(), restored, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
                "completed tick was accepted twice");
        }
    }

    void TestMixedObjectsAndFinalResults()
    {
        WorldSnapshot source = MakeSnapshot(1000);
        for (std::uint32_t index = 0; index < 60; ++index)
        {
            TransformSnapshot transform;
            transform.m_tick = source.m_tick;
            transform.m_objectId = 2000 + index;
            transform.m_transform.m_position = {0.0f, static_cast<float>(index), 0.0f};
            source.m_transforms.push_back(transform);
        }
        SnapshotAssembler assembler;
        WorldSnapshot restored;
        SnapshotInterest interest;
        for (const auto& packet : Encode(source))
        {
            assembler.Push(packet, restored, interest);
        }
        Require(restored.m_players.size() == 1000, "mixed snapshot players missing");
        Require(restored.m_transforms.size() == 60, "mixed snapshot transforms missing");
        Require(restored.m_transforms.back().m_transform.m_position.y == 59.0f, "transform changed");

        source.m_tick += 1;
        source.m_isMatchEnded = true;
        source.m_matchRemainingMilliseconds = 0;
        source.m_transforms.clear();
        const auto resultPackets = Encode(source);
        Require(resultPackets.size() > 32, "test must exercise result exceeding Reliable backlog");
        for (const auto& packet : resultPackets)
        {
            // 各分割が実際のReliable包装を通過できることを確認します。送信窓の制御はRuntimeが担当します。
            ReliableBundleEntry entry;
            entry.m_sequence = 1;
            entry.m_packetType = PACKET_TYPE::WORLD_SNAPSHOT;
            entry.m_payload = packet;
            ByteWriter writer;
            Require(ReliableBundleSerializer::Write(writer, std::span<const ReliableBundleEntry>(&entry, 1)),
                "result part could not fit Reliable bundle");
            ReliableBundle bundle;
            Require(ReliableBundleSerializer::Read(writer.GetBuffer(), bundle), "result bundle decode failed");
            assembler.Push(bundle.m_entries.front().m_payload, restored, interest);
        }
        Require(restored.m_isMatchEnded, "final result flag missing");
        Require(restored.m_players.size() == 1000, "final result roster incomplete");
    }

    void TestLossAndIsolation()
    {
        SnapshotAssembler assembler;
        WorldSnapshot output;
        output.m_tick = 5000;
        SnapshotInterest interest;
        const auto first = Encode(MakeSnapshot(21, 100));
        const auto next = Encode(MakeSnapshot(21, 101));
        Require(assembler.Push(first.front(), output, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
            "first partial snapshot failed");
        Require(assembler.Push(next.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
            "ticks incorrectly merged");
        Require(output.m_tick == 5000, "missing part changed live output");
        Require(assembler.Push(next.front(), output, interest) == SNAPSHOT_RECEIVE_RESULT::COMPLETE,
            "newer snapshot could not recover loss");
        Require(assembler.Push(first.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
            "stale completion overwrote newer state");
        assembler.Reset();
        Require(assembler.Push(first.front(), output, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
            "session reset retained old tick fence");
        Require(assembler.Push(first.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::COMPLETE,
            "reset prevented fresh session assembly");
    }

    void TestValidation()
    {
        const auto packets = Encode(MakeSnapshot(21));
        SnapshotAssembler assembler;
        WorldSnapshot output;
        output.m_tick = 999;
        SnapshotInterest interest;
        Require(assembler.Push(packets.front(), output, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
            "validation setup failed");
        auto conflicting = packets.front();
        conflicting.back() ^= 1;
        Require(assembler.Push(conflicting, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
            "conflicting duplicate accepted");
        auto inconsistent = packets.back();
        ReplaceFloat(inconsistent, 16, 81.0f);
        Require(assembler.Push(inconsistent, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
            "inconsistent interest metadata accepted");
        inconsistent = packets.back();
        inconsistent[SnapshotStream::PART_HEADER_SIZE + 7] ^= 1;
        Require(assembler.Push(inconsistent, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
            "inconsistent match time accepted");
        inconsistent = packets.back();
        ReplaceUInt16(inconsistent, 2, 3);
        Require(assembler.Push(inconsistent, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
            "inconsistent part count accepted");

        auto invalid = packets.back();
        ReplaceUInt16(invalid, 2, 0);
        Require(assembler.Push(invalid, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED, "zero parts accepted");
        ReplaceUInt16(invalid, 2, 4097);
        Require(assembler.Push(invalid, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED, "oversized parts accepted");
        invalid = packets.back();
        ReplaceUInt16(invalid, 0, 2);
        Require(assembler.Push(invalid, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED, "invalid index accepted");
        invalid = packets.back();
        ReplaceFloat(invalid, 4, std::numeric_limits<float>::infinity());
        Require(assembler.Push(invalid, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED, "infinite center accepted");
        ReplaceFloat(invalid, 4, 0.0f);
        ReplaceFloat(invalid, 16, -1.0f);
        Require(assembler.Push(invalid, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED, "negative radius accepted");
        invalid = packets.back();
        invalid.push_back(0);
        Require(assembler.Push(invalid, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED, "trailing bytes accepted");
        invalid = packets.back();
        invalid.pop_back();
        Require(assembler.Push(invalid, output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED, "truncated part accepted");
        Require(output.m_tick == 999, "rejected input changed output");
        Require(assembler.Push(packets.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::COMPLETE,
            "rejected parts poisoned valid pending state");
    }

    void TestDuplicateIdsAndAtomicWrite()
    {
        WorldSnapshot source = MakeSnapshot(21);
        auto packets = Encode(source);
        SnapshotAssembler assembler;
        WorldSnapshot output;
        output.m_tick = 999;
        SnapshotInterest interest;
        // 両分割は単独で正しいが、結合するとClientIdとObjectIdが重複する通信を作ります。
        const auto playerOffset = SnapshotStream::PART_HEADER_SIZE + SnapshotSerializer::SNAPSHOT_HEADER_SIZE;
        std::copy_n(packets.front().begin() + playerOffset, 8, packets.back().begin() + playerOffset);
        Require(assembler.Push(packets.front(), output, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
            "duplicate ID setup failed");
        Require(assembler.Push(packets.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
            "cross-part duplicate IDs accepted");
        Require(output.m_tick == 999, "invalid aggregate mutated output");

        const SnapshotStream::Packets sentinel{{1, 2, 3}};
        SnapshotStream::Packets rejected = sentinel;
        source.m_players.back().m_objectIdValue = source.m_players.front().m_objectIdValue;
        Require(!SnapshotStream::Write(source, interest, rejected), "duplicate object written");
        Require(rejected == sentinel, "failed write partially changed output");
        source = MakeSnapshot(21);
        source.m_players.back().m_hp = 0;
        Require(!SnapshotStream::Write(source, interest, rejected), "invalid last player written");
        Require(rejected == sentinel, "late validation failure changed output");
        interest.radius = std::numeric_limits<float>::quiet_NaN();
        Require(!SnapshotStream::Write(MakeSnapshot(1), interest, rejected), "NaN interest written");
    }

    void TestPendingBoundsAndExpiry()
    {
        SnapshotAssembler assembler;
        WorldSnapshot output;
        SnapshotInterest interest;
        for (std::uint32_t tick = 1; tick <= 5; ++tick)
        {
            const auto packets = Encode(MakeSnapshot(21, tick));
            Require(assembler.Push(packets.front(), output, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
                "pending window setup failed");
        }
        const auto evicted = Encode(MakeSnapshot(21, 1));
        Require(assembler.Push(evicted.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::REJECTED,
            "old packet displaced newer pending snapshot");

        assembler.Reset();
        const auto ordinary = Encode(MakeSnapshot(21, 10));
        WorldSnapshot finalSource = MakeSnapshot(21, 11);
        finalSource.m_isMatchEnded = true;
        const auto final = Encode(finalSource);
        assembler.Push(ordinary.front(), output, interest);
        assembler.Push(final.front(), output, interest);
        std::this_thread::sleep_for(std::chrono::milliseconds{1100});
        assembler.Expire();
        Require(assembler.Push(ordinary.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::PENDING,
            "expired ordinary parts were retained");
        Require(assembler.Push(final.back(), output, interest) == SNAPSHOT_RECEIVE_RESULT::COMPLETE,
            "reliable final result expired with ordinary snapshot");
    }
}

int main()
{
    try
    {
        TestRoundTrips();
        TestMixedObjectsAndFinalResults();
        TestLossAndIsolation();
        TestValidation();
        TestDuplicateIdsAndAtomicWrite();
        TestPendingBoundsAndExpiry();
        std::cout << "SnapshotStreamTests: 6 groups passed\n";
        return 0;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "SnapshotStreamTests: " << exception.what() << '\n';
        return 1;
    }
}
