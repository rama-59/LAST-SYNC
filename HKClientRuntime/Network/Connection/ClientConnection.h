#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <span>
#include <string>

#include "01-Core/ClientId.h"
#include "01-Core/UserId.h"
#include "12-Network/INetworkTransport.h"
#include "12-Network/Connection/ConnectionControlMessages.h"
#include "12-Network/NetworkProtocol.h"
#include "12-Network/Packet/PacketType.h"

/**
 * @brief クライアントの接続状態を表します。
 */
enum class CLIENT_CONNECTION_STATE
{
	DISCONNECTED,//! 未接続状態です。
	CONNECTING,  //! 接続中状態です。この間、500msごとにHandshakeを再送します。
	CONNECTED    //! 接続済み状態です。
};

/**
 * @brief クライアント側のハンドシェイク状態と再送を管理します。
 */
enum class CONNECT_FAILURE_REASON
{
    NONE,
    MAP_MISMATCH,
    NO_RESPONSE,
    VERSION_MISMATCH,
    SERVER_FULL,
    HIGH_LATENCY
};

class ClientConnection final
{
public:
    /**
     * @brief ClientConnectionを生成します。
     * @details Transport・接続先ID・通信バージョンを保存し、初期の利用者IDを生成します。
     * @param[in] _transport Handshake送信に使用するTransportです。
     * @param[in] _serverClientId 接続先サーバーを表すClientIdです。
     * @param[in] _protocolVersion 接続時に送信するプロトコルバージョンです。
     */
    ClientConnection(
        INetworkTransport& _transport,
        ClientId _serverClientId,
        std::uint16_t _protocolVersion);

    /**
     * @brief 接続処理を開始し、最初のHandshakeを即時送信します。
     * @details UserIdと新規nonceを確認し、前回の計測状態を初期化して接続中へ移り、Handshakeを送ります。
     */
    void StartConnecting();
    CONNECT_FAILURE_REASON GetConnectFailureReason() const { return connectFailureReason; }
    std::uint64_t GetExpectedMapFingerprint() const { return m_expectedMapFingerprint; }
    static const char* GetConnectFailureMessage(CONNECT_FAILURE_REASON _reason);
    std::uint64_t GetServerMapFingerprint() const
    {
        return m_serverMapFingerprint;
    }
    bool SetExpectedMapFingerprint(std::uint64_t _value)
    {
        // 接続中に比較基準を変えると、受信したAckとの互換性判定が変わってしまいます。
        if (m_state != CLIENT_CONNECTION_STATE::DISCONNECTED)
        {
            return false;
        }
        m_expectedMapFingerprint = _value;
        return true;
    }

    /**
     * @brief 接続中の経過時間を進め、必要に応じてHandshakeを再送します。
     * @details 経過時間を加算し、接続中は定期再送、接続後はTick補正とPing送信を行い、無通信が続けば切断します。
     * @param[in] _elapsedTime 前回更新からの経過時間です。
     */
    void Update(NetworkProtocol::ConnectionDuration _elapsedTime);

    /**
     * @brief 接続処理に関係する受信パケットを処理します。
     * @details 指定サーバーから接続中に届いたAckだけを復元し、ClientId・表示名・基準Tickを保存して接続済みに移ります。
     * @param[in] _source パケット送信元のClientIdです。
     * @param[in] _packetType 受信したパケット種別です。
     * @param[in] _payload 受信したペイロードです。
     * @return 正常なHandshakeAckを受理した場合はtrueを返します。
     */
    bool HandlePacket(
        ClientId _source,
        PACKET_TYPE _packetType,
        std::span<const std::uint8_t> _payload);

    /**
     * @brief 現在の接続状態を取得します。
     * @details 未接続・接続試行中・接続済みを表す内部状態を返します。
     * @return 現在の接続状態です。
     */
    CLIENT_CONNECTION_STATE GetState() const;

    /**
     * @brief サーバーから割り当てられたClientIdを取得します。
     * @details HandshakeAckから保存したIDを返します。接続状態の初期化時は無効IDです。
     * @return 未接続時はINVALID_CLIENT_ID、接続済みの場合は割当ClientIdです。
     */
    ClientId GetClientId() const;

    /**
     * @brief 次回接続時に要求する表示名を設定します。
     * @details 未接続時だけ前後の空白を除いて名前を検証し、次回Handshakeの要求名として保存します。
     * @param[in] _userName 設定する表示名です。
     * @return 未接続で正規化後の表示名が有効な場合はtrueを返します。
     */
    bool SetUserName(const std::string& _userName);

    /**
     * @brief 次回接続時に送信する永続IDとゲスト種別を設定します。
     * @details 未接続かつ有効なUserIdの場合だけ、IDとゲスト区分を保存します。
     * @param[in] _userId 設定する有効な永続IDです。
     * @param[in] _isGuest ゲスト接続の場合はtrueです。
     * @return 未接続かつUserIdが有効な場合はtrueを返します。
     */
    bool SetIdentity(const UserId& _userId, bool _isGuest);

    /**
     * @brief 現在の永続IDを取得します。
     * @details Handshakeに使用するUserIdを参照で返します。接続ごとのClientIdとは別の値です。
     * @return 接続再試行中も変化しない永続IDへの参照を返します。
     */
    const UserId& GetUserId() const;

    /**
     * @brief 現在の接続種別がゲストか取得します。
     * @details Handshakeで申告するゲスト区分の保存値を返します。
     * @return ゲスト接続の場合はtrueを返します。
     */
    bool IsGuest() const;

    /**
     * @brief 現在の表示名を取得します。
     * @details 接続済みならサーバー割当名、それ以外なら次の接続で要求する名前を返します。
     * @return 接続済みではサーバー割当名、それ以外では次回要求名を返します。
     */
    const std::string& GetPlayerName() const;

    /**
     * @brief HandshakeAckで受信したサーバーTickを取得します。
     * @details HandshakeAckまたはPongから保存したTickを返します。時間経過による推定は加えません。
     * @return 未接続時は0、接続済みの場合は受信したサーバーTickです。
     */
    std::uint32_t GetServerTick() const;
    std::uint64_t GetSnapshotStreamId() const { return m_snapshotStreamId; }

    /**
     * @brief Ping/Pongから推定した現在のサーバーTickを取得します。
     * @details 時間更新で進めた推定Tickを0以上に制限し、整数Tickへ変換して返します。
     * @return クライアント受信時刻まで進めたサーバーTick推定値です。
     */
    std::uint32_t GetEstimatedServerTick() const;

    /**
     * @brief Snapshot統計で使用するサーバー送信間隔を設定します。
     * @details 0または現在と同じ値は無視し、変更時は送信間隔とSnapshot受信統計を初期化します。
     * @param[in] _snapshotIntervalTicks サーバーがSnapshotを送る固定Tick間隔です。
     */
    void SetSnapshotIntervalTicks(std::uint32_t _snapshotIntervalTicks);

    /**
     * @brief Snapshot統計で使用している送信間隔を取得します。
     * @details 欠損数や到着間隔の推定に使っているSnapshot送信間隔をTick単位で返します。
     * @return Snapshot送信間隔です。
     */
    std::uint32_t GetSnapshotIntervalTicks() const;

    // 呼び出し側で内容を検証したサーバーパケットだけを通知し、無効な受信でタイムアウトを延長しません。
    // 接続済みの場合だけ最終受信からの経過時間を0へ戻し、タイムアウト判定を更新します。
    void NotifyValidServerPacket();
    // 送信履歴に対応するPongからRTTを測り、サーバーTickの補正目標を更新します。
    // 送信履歴に一致する応答からRTT中央値を求め、サーバーTickに半RTTを加えた値を補正目標にします。
    bool HandlePong(ClientId _source, std::span<const std::uint8_t> _payload);
    // サーバーの切断通知を処理する関数
    // 接続先と本文を検証し、受け取った理由で切断します。通知元への再通知は行いません。
    bool HandleDisconnect(ClientId _source, std::span<const std::uint8_t> _payload);
    // クライアント側の接続を終了する関数
    // 必要ならサーバーへ理由を通知し、未接続状態へ移ってID・時計・通信統計を初期化します。
    void Disconnect(DISCONNECT_REASON _reason, bool _notifyServer);
    // RTT計測済みか確認する関数
    // 送信履歴と一致するPongを受理してRTTを記録したかを返します。
    bool HasRtt() const;
    // 直近の往復通信時間を取得する関数
    // 最後に受理したPongの送信から受信までの時間をミリ秒で返します。
    std::chrono::milliseconds GetLatestRtt() const;
    // 平滑化した往復通信時間を取得する関数
    // 保存した直近RTTサンプルの中央値をミリ秒で返します。
    std::chrono::milliseconds GetSmoothedRtt() const;
    // サーバーの無通信時間を取得する関数
    // 有効パケットの受信通知からUpdateで積算した経過時間を返します。
    NetworkProtocol::ConnectionDuration GetTimeSinceLastServerPacket() const;
    // 最後の切断理由を取得する関数
    // 切断時に保存した理由を返します。新しい接続試行を始めるとNoneへ戻ります。
    DISCONNECT_REASON GetLastDisconnectReason() const;

    /**
     * @brief WorldSnapshotの到着状況を統計へ記録します。
     * @details 新しいTickだけを数え、Tick差から欠損数、実到着間隔から最大間隔と平滑化ジッターを更新します。
     * @param[in] _snapshotTick 受信したWorldSnapshotのサーバーTickです。
     */
    void NotifyWorldSnapshot(std::uint32_t _snapshotTick);

    /**
     * @brief 受信したWorldSnapshot数を取得します。
     * @details 新しいTickとして受理した件数を返し、古いTickや重複受信は含めません。
     * @return 受信したWorldSnapshot数です。
     */
    std::uint64_t GetSnapshotReceivedCount() const;

    /**
     * @brief 推定した欠落WorldSnapshot数を取得します。
     * @details 受信Tickの間隔と設定送信間隔から不足すると判断した累計件数を返します。
     * @return 欠落したと推定されるWorldSnapshot数です。
     */
    std::uint64_t GetSnapshotLostCount() const;

    /**
     * @brief 推定WorldSnapshotロス率を取得します。
     * @details 欠損数を受信数と欠損数の合計で割って百分率にし、合計0なら0を返します。
     * @return 受信数と欠落数の合計に対する欠落率を百分率で返します。
     */
    double GetSnapshotLossRatePercent() const;

    /**
     * @brief 最新WorldSnapshotの到着間隔を取得します。
     * @details 受信統計に保存した、連続する新しいSnapshotの実到着時間差を返します。
     * @return 最新WorldSnapshot間の実際の到着間隔です。
     */
    NetworkProtocol::ConnectionDuration GetLatestSnapshotInterval() const;

    /**
     * @brief WorldSnapshot到着間隔のジッターを取得します。
     * @details 期待間隔と実到着間隔の差を1/16ずつ反映した、平滑化済みの値を返します。
     * @return 期待到着間隔との差を平滑化した値です。
     */
    NetworkProtocol::ConnectionDuration GetSnapshotJitter() const;

    /**
     * @brief セッション中に観測したSnapshot到着間隔の最大値を取得します。
     * @details 受信統計の最大到着間隔を返します。統計の初期化時には0へ戻ります。
     * @return 観測したSnapshot到着間隔の最大値です。
     */
    NetworkProtocol::ConnectionDuration GetMaximumSnapshotInterval() const;

private:
    /**
     * @brief 現在のプロトコルバージョンを格納したHandshakeを送信します。
     * @details 通信版・要求名・UserId・ゲスト区分・接続nonceを直列化し、Unreliableで接続先へ送ります。
     * @return Handshakeをシリアライズして送信処理へ渡せた場合はtrueを返します。
     */
    bool SendHandshake();
    // 新しい接続試行を識別するnonceを生成します。
    // GUID末尾8バイトから64bit値を作り、0なら再生成し、GUID生成失敗時は0を返します。
    std::uint64_t CreateConnectionNonce() const;
    // RTT計測用のPingを送信する関数
    // 接続経過時間を本文へ入れ、照合用の送信時刻を件数上限付きで保存してUnreliableで送ります。
    bool SendPing();
    // 切断理由をサーバーへ通知する関数
    // 切断理由を直列化してReliableへ渡します。直後のプロセス終了までに届く保証はありません。
    bool SendDisconnect(DISCONNECT_REASON _reason);

    /**
     * @brief 接続に紐づく状態を初期状態へ戻します。
     * @details 割当ID・表示名・通信タイマー・RTT履歴・推定Tick・Snapshot統計を初期値へ戻します。
     */
    void ResetConnectedState();

    struct PendingPing
    {
        std::uint32_t m_timestampMilliseconds = 0;
        NetworkProtocol::ConnectionDuration m_sentAt{ 0 };
    };

    /** @brief WorldSnapshot到着状況の統計値を保持します。 */
    struct SnapshotStatistics
    {
        std::uint32_t m_lastTick = 0;
        NetworkProtocol::ConnectionDuration m_lastArrivalTime{ 0 };
        NetworkProtocol::ConnectionDuration m_latestInterval{ 0 };
        NetworkProtocol::ConnectionDuration m_maximumInterval{ 0 };
        NetworkProtocol::ConnectionDuration m_jitter{ 0 };
        std::uint64_t m_receivedCount = 0;
        std::uint64_t m_lostCount = 0;
        bool m_hasTiming = false;
    };

private:
	// 接続中のHandshake再送間隔
	static constexpr NetworkProtocol::ConnectionDuration HANDSHAKE_RETRY_INTERVAL = std::chrono::milliseconds{ 500 };
    static constexpr std::size_t MAX_PENDING_PINGS = 4;// 応答待ちPingの最大件数
	static constexpr std::size_t RTT_SAMPLE_COUNT = 5;// RTT中央値を求めるために保持する直近サンプル数
	static constexpr std::uint32_t SERVER_TICK_RATE = 60;// サーバーのTick進行速度（1秒あたりのTick数）
	static constexpr std::uint32_t DEFAULT_SNAPSHOT_INTERVAL_TICKS = 3;// サーバーがSnapshotを送る固定Tick間隔の初期値
	static constexpr double MAX_SERVER_TICK_CORRECTION_RATE = 6.0;// サーバーTick補正の最大速度（1秒あたりのTick補正量）
	static constexpr double SERVER_TICK_RESYNC_THRESHOLD = 12.0;// これ以上遅れていれば徐々に補正せず即時に追いつくTick差（約200ms）

    CONNECT_FAILURE_REASON connectFailureReason = CONNECT_FAILURE_REASON::NONE;
    NetworkProtocol::ConnectionDuration handshakeElapsed{ 0 };
	INetworkTransport& m_transport;//!< Handshake送信に使用するTransport
	ClientId m_serverClientId = INVALID_CLIENT_ID;//!< 接続先サーバーを表すClientId
	std::uint64_t m_expectedMapFingerprint = 0;//!< 接続前に設定されたサーバーマップの期待値
	std::uint16_t m_protocolVersion = 0;//!< 接続時に送信するプロトコルバージョン
	CLIENT_CONNECTION_STATE m_state = CLIENT_CONNECTION_STATE::DISCONNECTED;//!< 現在の接続状態
	ClientId m_clientId = INVALID_CLIENT_ID;//!< サーバーから割り当てられたClientId
	std::string m_requestedUserName = "Player";//!< 次回接続時に要求する表示名
	std::string m_assignedUserName = "Player";//!< サーバーから割り当てられた表示名
	UserId m_userId{};//!< 次回接続時に送信する永続ID
	std::uint64_t m_connectionNonce = 0;//!< 新しい接続試行を識別するnonce
	bool m_isGuest = true;//!< 次回接続時に送信するゲスト区分
	std::uint32_t m_serverTick = 0;//!< HandshakeAckで受信したサーバーTick
	NetworkProtocol::ConnectionDuration m_retryElapsedTime{ 0 };//!< 接続中のHandshake再送間隔の経過時間
	NetworkProtocol::ConnectionDuration m_connectionElapsedTime{ 0 };//!< 接続中の経過時間（Ping送信に使用）
	NetworkProtocol::ConnectionDuration m_pingElapsedTime{ 0 };//!< Ping送信間隔の経過時間
	NetworkProtocol::ConnectionDuration m_timeSinceLastServerPacket{ 0 };//!< サーバーからの有効パケット受信からの経過時間
	std::deque<PendingPing> m_pendingPings;//!< 応答待ちPingの送信履歴
	std::chrono::milliseconds m_latestRtt{ 0 };//!< 最後に受理したPongの送信から受信までの時間
	std::chrono::milliseconds m_smoothedRtt{ 0 };//!< 保存した直近RTTサンプルの中央値
    std::deque<std::chrono::milliseconds> m_rttSamples; //!< 外れ値を除くために保持する直近RTTです。
    bool m_hasRtt = false;
    double m_estimatedServerTick = 0.0; //!< 単調増加するサーバーTick推定値です。
    double m_remainingServerTickCorrection = 0.0; //!< 時間をかけて適用する同期補正です。
	DISCONNECT_REASON m_lastDisconnectReason = DISCONNECT_REASON::NONE;//!< 切断時に保存した理由
	SnapshotStatistics m_snapshotStatistics;//!< WorldSnapshot到着状況の統計値
	std::uint32_t m_snapshotIntervalTicks = DEFAULT_SNAPSHOT_INTERVAL_TICKS;//!< WorldSnapshot統計で使用するサーバー送信間隔
    std::uint64_t m_snapshotStreamId = 0;
	std::uint64_t m_serverMapFingerprint = 0;//!< サーバーから受信したマップのFingerprint
};
