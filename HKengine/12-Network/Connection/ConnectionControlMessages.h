#pragma once

#include <cstdint>

// Pingに載せた送信元の時刻をPongで返す。送信元の時計だけで往復時間を求められる。
struct PingPongMessage
{
    std::uint32_t m_timestampMilliseconds = 0;
    std::uint32_t m_serverTick = 0; //!< Pong生成時のサーバー固定Tickです。Ping送信時は0です。
};

/**
 * @brief サーバーが全クライアントへ共有する実行中の遅延設定です。
 */
struct RuntimeNetworkSettingsMessage
{
    std::uint32_t m_revision = 1; //!< 設定変更ごとに増加する同期番号です。
    std::uint32_t m_snapshotIntervalTicks = 3; //!< Snapshotを配信する固定Tick間隔です。
    std::uint32_t m_remoteInterpolationDelayMilliseconds = 100; //!< 他プレイヤーの表示遅延です。
    float m_remoteCorrectionSpeed = 2.5f; //!< 他プレイヤーの表示補正速度上限です。
};

// NONEはまだ切断理由がない状態の初期値。送信する切断通知には実際の理由を付ける。
enum class DISCONNECT_REASON : std::uint8_t
{
    NONE = 0,
    CLIENT_SHUTDOWN = 1,
    SERVER_SHUTDOWN = 2,
    TIMEOUT = 3,
    PROTOCOL_ERROR = 4,
    KICKED = 5,
};

struct DisconnectMessage
{
    DISCONNECT_REASON m_reason = DISCONNECT_REASON::NONE;
};
