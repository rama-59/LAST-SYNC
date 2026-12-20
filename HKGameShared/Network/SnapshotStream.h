#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "HKGameShared/World/WorldSnapshot.h"

// 同期した範囲をサーバーの確定位置とともに伝え、クライアントの表示と判定を一致させます。
struct SnapshotInterest
{
    Vector3 center{};
    float radius = 0.0f;
    float hysteresis = 0.0f;
};

namespace SnapshotStream
{
    using Packets = std::vector<std::vector<std::uint8_t>>;

    inline constexpr std::size_t PART_HEADER_SIZE = 24;
    // 接続人数の設定ではなく、未完成データによる受信メモリ占有を制限します。
    inline constexpr std::uint16_t MAX_PART_COUNT = 4096;

    // 全要素の検証と全分割の生成に成功した場合だけ、出力一覧を置き換えます。
    bool Write(
        const WorldSnapshot& _snapshot,
        const SnapshotInterest& _interest,
        Packets& _packets);
}

enum class SNAPSHOT_RECEIVE_RESULT
{
    REJECTED,
    PENDING,
    COMPLETE
};

// 部分受信ではワールドを変更せず、同じTickの全分割がそろった時だけ完全な一覧を返します。
class SnapshotAssembler
{
public:
    SNAPSHOT_RECEIVE_RESULT Push(
        std::span<const std::uint8_t> _payload,
        WorldSnapshot& _snapshot,
        SnapshotInterest& _interest);

    void Reset();
    void Expire();

private:
    struct PendingSnapshot
    {
        WorldSnapshot header;
        SnapshotInterest interest;
        SnapshotStream::Packets parts;
        std::size_t receivedCount = 0;
        std::chrono::steady_clock::time_point startedAt;
    };

    static constexpr std::size_t MAX_PENDING_SNAPSHOTS = 4;
    std::map<std::uint32_t, PendingSnapshot> pendingSnapshots;
    std::uint32_t lastCompletedTick = 0;
    bool isCompleted = false;
};
