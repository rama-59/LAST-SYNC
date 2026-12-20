#pragma once

#include <chrono>
#include "BattleProtocolContract.h"
#include <cstddef>
#include <cstdint>

#include "01-Core/ClientId.h"

/**
 * @brief ネットワークプロトコルで共有する固定値を定義します。
 */
namespace NetworkProtocol
{
    // 接続管理へ渡す実経過時間です。ゲーム状態を表す整数Tickとは区別します。
    using ConnectionDuration = std::chrono::microseconds;

    inline constexpr ClientId SERVER_CLIENT_ID = 1;
    inline constexpr ClientId FIRST_CLIENT_ID = 2;
    // Handshake時に双方の値を照合します。通信形式を非互換に変更する際は更新が必要です。
    inline constexpr std::uint16_t PROTOCOL_VERSION = BattleProtocolContract::ProtocolVersion;
    inline constexpr std::uint16_t DEFAULT_SERVER_PORT = BattleProtocolContract::DefaultServerPort;
    inline constexpr ConnectionDuration PING_INTERVAL = std::chrono::seconds{ 1 };
    inline constexpr ConnectionDuration CONNECTION_TIMEOUT = std::chrono::seconds{ 5 };
    inline constexpr ConnectionDuration HAPPY_EYEBALLS_ATTEMPT_DELAY = std::chrono::milliseconds{ 250 };
    // 1接続が同時に保持できる未確定経路の上限です。送信元ポートを変えた再送で候補が増え続けないようにします。
    inline constexpr std::size_t MAX_ENDPOINT_CANDIDATES = 8;
    // 未確定セッションへ新しい経路候補を追加できる期間です。過ぎた候補は拒否し、タイムアウトも延長しません。
    inline constexpr ConnectionDuration ENDPOINT_CANDIDATE_WINDOW = CONNECTION_TIMEOUT;
    // 1回の受信処理で読むデータグラムの上限です。残りはソケットに残し次フレームで処理します。
    inline constexpr std::size_t MAX_DATAGRAMS_PER_POLL = 1024;
}
