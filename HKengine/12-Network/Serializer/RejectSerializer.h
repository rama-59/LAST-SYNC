#pragma once
#include <cstdint>
#include <span>
#include "ByteReader.h"

// 認証前でも解釈できる固定11バイト本文。公開情報だけを扱う。
enum class REJECT_REASON : std::uint8_t
{
    VERSION_MISMATCH = 1,
    MAP_MISMATCH = 2,
    SERVER_FULL = 3,
    HIGH_LATENCY = 4
};

struct RejectMessage
{
    REJECT_REASON reason = REJECT_REASON::VERSION_MISMATCH;
    std::uint16_t serverVersion = 0;
    std::uint64_t serverFingerprint = 0;
};

namespace RejectSerializer
{
    // 割当IDが発行される前の通知を読む。受信側は理由と公開情報から接続失敗を表示する。
    inline bool Read(std::span<const std::uint8_t> _payload, RejectMessage& _message)
    {
        // 本文は拒否理由1バイト、サーバーの通信版2バイト、マップ指紋8バイト。
        if (_payload.size() != 11)
        {
            return false;
        }
        ByteReader reader(_payload);
        std::uint8_t reason = 0;
        std::uint32_t high = 0;
        std::uint32_t low = 0;
        RejectMessage restored;
        if (!reader.ReadUInt8(reason))
        {
            return false;
        }
        if (reason < 1)
        {
            return false;
        }
        if (reason > 4)
        {
            return false;
        }
        if (!reader.ReadUInt16(restored.serverVersion))
        {
            return false;
        }
        if (restored.serverVersion == 0)
        {
            return false;
        }
        if (!reader.ReadUInt32(high))
        {
            return false;
        }
        if (!reader.ReadUInt32(low))
        {
            return false;
        }
        // 全項目を検証してから指紋を結合し、呼び出し側の結果を更新する。
        restored.reason = static_cast<REJECT_REASON>(reason);
        restored.serverFingerprint = (static_cast<std::uint64_t>(high) << 32) | low;
        _message = restored;
        return true;
    }
}
