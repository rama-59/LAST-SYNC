#pragma once

#include <cstdint>// uint8_t

/**
 * @brief ネットワークパケットの種類を表す列挙型です。
 * @details 値は通信上の1バイトの識別子です。項目の追加・退役時も既存の番号は詰め直しません。
 */
enum class PACKET_TYPE : uint8_t
{
    NONE = 0,

    // 接続確定前の参加要求・応答・拒否。
    HANDSHAKE = 1,
    HANDSHAKE_ACK = 2,
    REJECT = 3,

    PLAYER_COMMAND = 10,
    TRANSFORM_SNAPSHOT = 11,
    WORLD_SNAPSHOT = 12,
    PROJECTILE_SPAWN = 13,
    PROJECTILE_IMPACT = 14,
    DAMAGE_APPLIED = 15,
    PLAYER_KILLED = 16,
    WORLD_SNAPSHOT_PART = 17,
    SCOREBOARD_PART = 18,
    SHOT_TRACE = 19,

    PING = 20,
    PONG = 21,

    // 差分Snapshotのページ、スロット定義、戦績・名前、量子化済みの戦闘通知。
    COMBAT_EVENTS = 23,
    QUANTIZED_SNAPSHOT = 24,
    ENTITY_DEFINITIONS = 25,
    PLAYER_METADATA = 26,
    PLAYER_IDENTITY = 27,
    QUANTIZED_SHOT_TRACE = 28,
    SNAPSHOT_BASELINE_REQUEST = 29,

    // 再送用の束と受領確認、接続終了や同期設定の制御通知。
    RELIABLE = 30,
    DISCONNECT = 31,
    RUNTIME_NETWORK_SETTINGS = 32,
    RELIABLE_ACK = 33,
    // Snapshotページと同じ配信Tickの戦闘通知をまとめる形式。
    SNAPSHOT_EVENTS = 34,
    MATCH_STATUS = 35,

    CHAT = 40,
};
