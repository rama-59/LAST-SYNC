#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "01-Core/ClientId.h"

// 関心範囲外のプレイヤーも、ワールドの生成を伴わず一覧へ表示するための最小情報です。
struct PlayerScore
{
    ClientId clientId = INVALID_CLIENT_ID;
    std::uint16_t kills = 0;
    std::uint16_t deaths = 0;
    bool isWinner = false;
};

namespace ScoreboardStream
{
    using Packets = std::vector<std::vector<std::uint8_t>>;

    inline constexpr std::size_t PART_HEADER_SIZE = 10;
    inline constexpr std::size_t SCORE_ENTRY_SIZE = 9;
    inline constexpr std::uint16_t MAX_PART_COUNT = 4096;

    // 全件の検証と分割生成に成功した場合だけ、出力一覧を置き換えます。
    bool Write(std::uint32_t _tick, const std::vector<PlayerScore>& _scores, Packets& _packets);
}

class ScoreboardAssembler
{
public:
    // 全分割がそろった新しい一覧だけを公開し、途中受信・不正値では出力を変更しません。
    bool Push(std::span<const std::uint8_t> _payload, std::vector<PlayerScore>& _scores);
    void Reset();

private:
    struct PendingScoreboard
    {
        ScoreboardStream::Packets parts;
        std::size_t receivedCount = 0;
        std::chrono::steady_clock::time_point startedAt;
    };

    void Expire();

    static constexpr std::size_t MAX_PENDING_SCOREBOARDS = 4;
    std::map<std::uint32_t, PendingScoreboard> pendingScoreboards;
    std::uint32_t lastCompletedTick = 0;
    bool isCompleted = false;
};
