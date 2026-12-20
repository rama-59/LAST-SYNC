#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

#include "HKGameShared/Network/ScoreboardStream.h"

namespace
{
    void Require(bool _isValid, const char* _message)
    {
        if (!_isValid)
        {
            throw std::runtime_error(_message);
        }
    }

    std::vector<PlayerScore> MakeScores(std::size_t _count)
    {
        std::vector<PlayerScore> scores;
        for (std::size_t index = 0; index < _count; ++index)
        {
            PlayerScore score;
            score.clientId = static_cast<ClientId>(index + 2);
            score.kills = static_cast<std::uint16_t>(index * 3);
            score.deaths = static_cast<std::uint16_t>(index * 2);
            score.isWinner = index == 0;
            scores.push_back(score);
        }
        return scores;
    }

    ScoreboardStream::Packets Encode(std::size_t _count, std::uint32_t _tick = 100)
    {
        ScoreboardStream::Packets packets;
        Require(ScoreboardStream::Write(_tick, MakeScores(_count), packets), "encode failed");
        return packets;
    }

    void ReplaceUInt16(std::vector<std::uint8_t>& _packet, std::size_t _offset, std::uint16_t _number)
    {
        _packet[_offset] = static_cast<std::uint8_t>(_number >> 8);
        _packet[_offset + 1] = static_cast<std::uint8_t>(_number);
    }

    void TestRoundTrips()
    {
        for (std::size_t count : {0, 1, 20, 21, 100, 132, 133, 1000})
        {
            const auto source = MakeScores(count);
            const auto packets = Encode(count);
            ScoreboardAssembler assembler;
            auto restored = MakeScores(1);
            restored.front().clientId = 9999;
            for (std::size_t remaining = packets.size(); remaining > 0; --remaining)
            {
                const auto& packet = packets[remaining - 1];
                Require(packet.size() <= 1200, "packet exceeds payload limit");
                const bool isComplete = assembler.Push(packet, restored);
                if (remaining == 1)
                {
                    Require(isComplete, "reverse-order roster did not complete");
                }
                else
                {
                    Require(!isComplete, "partial roster was published");
                    Require(restored.size() == 1, "partial roster changed output size");
                    Require(restored.front().clientId == 9999, "partial roster changed output");
                }
            }
            Require(restored.size() == source.size(), "restored count changed");
            for (std::size_t index = 0; index < source.size(); ++index)
            {
                Require(restored[index].clientId == source[index].clientId, "client ID changed");
                Require(restored[index].kills == source[index].kills, "kills changed");
                Require(restored[index].deaths == source[index].deaths, "deaths changed");
                Require(restored[index].isWinner == source[index].isWinner, "winner changed");
            }
        }
    }

    void TestWriteValidation()
    {
        ScoreboardStream::Packets packets{{11, 22}};
        auto scores = MakeScores(2);
        scores.back().clientId = scores.front().clientId;
        Require(!ScoreboardStream::Write(1, scores, packets), "duplicate send ID accepted");
        Require(packets.front().size() == 2, "failed write replaced output");
        scores = MakeScores(1);
        scores.front().clientId = INVALID_CLIENT_ID;
        Require(!ScoreboardStream::Write(1, scores, packets), "invalid send ID accepted");
        scores.resize(std::size_t{4096} * 132 + 1);
        Require(!ScoreboardStream::Write(1, scores, packets), "unbounded send accepted");
    }

    void TestMalformedPackets()
    {
        const auto valid = Encode(1).front();
        std::vector<std::vector<std::uint8_t>> invalidPackets;
        for (std::size_t length = 0; length < valid.size(); ++length)
        {
            invalidPackets.emplace_back(valid.begin(), valid.begin() + length);
        }
        auto malformed = valid;
        malformed.push_back(0);
        invalidPackets.push_back(malformed);
        malformed = valid;
        malformed[18] = 2;
        invalidPackets.push_back(malformed);
        malformed = valid;
        std::fill(malformed.begin() + 10, malformed.begin() + 14, std::uint8_t{0});
        invalidPackets.push_back(malformed);
        for (std::uint16_t count : {std::uint16_t{0}, std::uint16_t{4097}})
        {
            malformed = valid;
            ReplaceUInt16(malformed, 6, count);
            invalidPackets.push_back(malformed);
        }
        malformed = valid;
        ReplaceUInt16(malformed, 4, 1);
        invalidPackets.push_back(malformed);
        malformed = valid;
        ReplaceUInt16(malformed, 8, 133);
        invalidPackets.push_back(malformed);
        malformed = Encode(0).front();
        ReplaceUInt16(malformed, 6, 2);
        invalidPackets.push_back(malformed);
        invalidPackets.emplace_back(std::size_t{1201}, std::uint8_t{0});
        for (const auto& packet : invalidPackets)
        {
            ScoreboardAssembler assembler;
            auto restored = MakeScores(1);
            restored.front().clientId = 9999;
            Require(!assembler.Push(packet, restored), "malformed packet accepted");
            Require(restored.front().clientId == 9999, "malformed packet changed output");
        }
    }

    void TestDuplicateParts()
    {
        const auto packets = Encode(265);
        ScoreboardAssembler assembler;
        std::vector<PlayerScore> restored;
        Require(!assembler.Push(packets[0], restored), "first part completed");
        Require(!assembler.Push(packets[0], restored), "duplicate part completed");
        auto conflicting = packets[0];
        conflicting[14] = 5;
        Require(!assembler.Push(conflicting, restored), "conflicting duplicate completed");
        auto wrongCount = packets[1];
        ReplaceUInt16(wrongCount, 6, 4);
        Require(!assembler.Push(wrongCount, restored), "inconsistent count completed");
        Require(!assembler.Push(packets[1], restored), "duplicate increased received count");
        Require(assembler.Push(packets[2], restored), "valid completion failed");
        Require(restored.front().kills == 0, "conflicting duplicate overwrote stored state");
        Require(restored.size() == 265, "duplicate changed roster length");
    }

    void TestDuplicateClientIds()
    {
        auto packets = Encode(133);
        std::copy(packets[0].begin() + 10, packets[0].begin() + 14, packets[1].begin() + 10);
        ScoreboardAssembler assembler;
        auto restored = MakeScores(1);
        restored.front().clientId = 9999;
        Require(!assembler.Push(packets[0], restored), "first part completed");
        Require(!assembler.Push(packets[1], restored), "cross-part duplicate ID accepted");
        Require(restored.front().clientId == 9999, "duplicate ID changed output");

        packets = Encode(2);
        std::copy(packets[0].begin() + 10, packets[0].begin() + 14, packets[0].begin() + 19);
        Require(!assembler.Push(packets[0], restored), "same-part duplicate ID accepted");
    }

    void TestStaleAndReset()
    {
        ScoreboardAssembler assembler;
        std::vector<PlayerScore> restored;
        Require(assembler.Push(Encode(1, 2).front(), restored), "first completed tick rejected");
        Require(!assembler.Push(Encode(2, 1).front(), restored), "stale tick accepted");
        Require(!assembler.Push(Encode(2, 2).front(), restored), "completed duplicate accepted");
        Require(restored.size() == 1, "stale tick changed output");
        assembler.Reset();
        Require(assembler.Push(Encode(2, 0).front(), restored), "reset retained completed tick");
    }

    void TestPendingBudget()
    {
        ScoreboardAssembler assembler;
        std::vector<PlayerScore> restored;
        for (std::uint32_t tick = 10; tick <= 14; ++tick)
        {
            Require(!assembler.Push(Encode(133, tick).front(), restored), "partial tick completed");
        }
        Require(!assembler.Push(Encode(133, 10).back(), restored), "evicted old tick completed");
        Require(assembler.Push(Encode(133, 11).back(), restored), "old packet evicted useful pending tick");
    }

    void TestExpiry()
    {
        const auto packets = Encode(133);
        ScoreboardAssembler assembler;
        std::vector<PlayerScore> restored;
        Require(!assembler.Push(packets.front(), restored), "first part completed");
        std::this_thread::sleep_for(std::chrono::milliseconds{2100});
        Require(!assembler.Push(packets.back(), restored), "expired roster completed");
        Require(assembler.Push(packets.front(), restored), "fresh parts could not complete after expiry");
    }
}

int main()
{
    TestRoundTrips();
    TestWriteValidation();
    TestMalformedPackets();
    TestDuplicateParts();
    TestDuplicateClientIds();
    TestStaleAndReset();
    TestPendingBudget();
    TestExpiry();
    std::cout << "ScoreboardStream: 8 test groups passed\n";
}
