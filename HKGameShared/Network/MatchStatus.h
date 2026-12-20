#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include "01-Core/ClientId.h"
#include "12-Network/NetworkProtocol.h"
#include "12-Network/Serializer/ByteReader.h"

// サーバーが配信する対戦ルールとチーム・リングの表示状態です。
struct MatchStatus
{
    struct Member
    {
        ClientId clientId = INVALID_CLIENT_ID;
        std::uint8_t team = 0;
        std::uint16_t kills = 0;
        std::uint16_t deaths = 0;
    };
    std::uint64_t streamId = 0;
    std::uint32_t tick = 0;
    std::uint8_t mode = 0;
    std::uint8_t ownTeam = 0;
    std::uint16_t teamScores[2]{};
    std::uint8_t aliveCount = 0;
    std::uint16_t radiusDecimeters = 0;
    std::array<float, 3> ringCenterMeters{}; // X、足元の高さY、Z。受信時にメートルへ戻します。
    std::uint32_t personalDamage = 0;
    std::uint16_t personalKills = 0;
    ClientId spectatorTarget = INVALID_CLIENT_ID;
    std::uint8_t memberCount = 0;
    std::array<Member, 8> members{};

    enum class Relation { Unknown, Ally, Enemy };

    // 自分以外の参加者に対して、サーバーが確定したモードと所属から敵味方を返します。
    Relation GetRelation(ClientId _other) const
    {
        if (mode == 5) return Relation::Enemy;
        const auto team = GetTeam(_other);
        if (mode == 0 || ownTeam == 0 || team == 0) return Relation::Unknown;
        return team == ownTeam ? Relation::Ally : Relation::Enemy;
    }

    // InのIDに対応する確定チームを返します。未登録の場合は0を返します。
    std::uint8_t GetTeam(ClientId _clientId) const
    {
        for (std::uint8_t index = 0; index < memberCount; ++index)
        {
            if (members[index].clientId == _clientId) return members[index].team;
        }
        return 0;
    }

    // Inの本文を全検証した後だけOutへ反映します。切れた本文や矛盾する名簿は拒否します。
    static bool Read(std::span<const std::uint8_t> _payload, MatchStatus& _out)
    {
        ByteReader reader(_payload);
        MatchStatus next;
        std::uint32_t streamHigh = 0, streamLow = 0;
        if (!reader.ReadUInt32(streamHigh) || !reader.ReadUInt32(streamLow) ||
            !reader.ReadUInt32(next.tick) || !reader.ReadUInt8(next.mode) ||
            !reader.ReadUInt8(next.ownTeam) || !reader.ReadUInt16(next.teamScores[0]) ||
            !reader.ReadUInt16(next.teamScores[1]) || !reader.ReadUInt8(next.aliveCount) ||
            !reader.ReadUInt16(next.radiusDecimeters) || !reader.ReadUInt8(next.memberCount)) return false;
        next.streamId = (static_cast<std::uint64_t>(streamHigh) << 32) | streamLow;
        if (next.streamId == 0 || next.mode < 1 || next.mode > 5 || next.aliveCount > 100 ||
            next.memberCount > next.members.size()) return false;
        if (next.mode == 5)
        {
            if (next.ownTeam != 0 || next.memberCount != 0 || next.radiusDecimeters > 4100) return false;
            for (float& axis : next.ringCenterMeters)
            {
                std::uint16_t raw;
                if (!reader.ReadUInt16(raw)) return false;
                axis = std::bit_cast<std::int16_t>(raw) * 0.1f;
            }
            if (!reader.ReadUInt32(next.personalDamage) || !reader.ReadUInt16(next.personalKills)) return false;
        }
        else if (next.ownTeam < 1 || next.ownTeam > 2 || next.memberCount > next.mode * 2 ||
                 next.aliveCount > next.mode * 2 || next.radiusDecimeters != 0) return false;
        std::array<std::uint8_t, 2> teamSizes{};
        for (std::uint8_t index = 0; index < next.memberCount; ++index)
        {
            auto& member = next.members[index];
            if (!reader.ReadUInt32(member.clientId) || !reader.ReadUInt8(member.team) ||
                !reader.ReadUInt16(member.kills) || !reader.ReadUInt16(member.deaths) ||
                !IsValidClientId(member.clientId) || member.team < 1 || member.team > 2) return false;
            if (++teamSizes[member.team - 1] > next.mode) return false;
            for (std::uint8_t previous = 0; previous < index; ++previous)
            {
                if (next.members[previous].clientId == member.clientId) return false;
            }
        }
        if (!reader.ReadUInt32(next.spectatorTarget) || next.spectatorTarget == NetworkProtocol::SERVER_CLIENT_ID ||
            reader.GetRemainingSize() != 0) return false;
        _out = next;
        return true;
    }
};
