// 【クライアント側の接続状態】
// Disconnected → StartConnecting → Connecting → HandshakeAck受理 → Connected。
// ConnectingではHandshakeを再送し、ConnectedではPing/Pong・タイムアウト・サーバーTick推定を更新します。
// ClientIdは今回の接続でサーバーから割り当てられる番号、UserIdは利用者の識別子です。
// nonceは1回の接続試行の識別子です。候補IPを変えても同じ試行なら同じnonceを送ります。
//
// 【時刻の2種類】
// ConnectionDurationは実経過時間、serverTickはサーバーのゲーム更新回数です。
// RTTはPingを送ってPongが戻るまでの往復時間で、サーバー時計とPC時計の絶対値を直接比較しません。
// 推定Tickの誤差はm_remainingServerTickCorrectionへ残し、Updateで少しずつ解消します。

#include "ClientConnection.h"
#include "02-Debug/Logger.h"

#include <algorithm>
#include <format>
#include "12-Network/Serializer/RejectSerializer.h"
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>

#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/Serializer/ConnectionControlSerializer.h"
#include "12-Network/Serializer/HandshakeSerializer.h"
#include "12-Network/UserName.h"

// クライアントの接続管理を初期化する関数
// Transport・接続先ID・通信バージョンを保存し、初期の利用者IDを生成します。
ClientConnection::ClientConnection(
    INetworkTransport& _transport,
    ClientId _serverClientId,
    std::uint16_t _protocolVersion)
    : m_transport(_transport)
    , m_serverClientId(_serverClientId)
    , m_protocolVersion(_protocolVersion)
    , m_userId(UserIdUtility::Create())
{}

// 新しい接続試行を開始し、初回Handshakeを直ちに送信します。
// UserIdと新規nonceを確認し、前回の計測状態を初期化して接続中へ移り、Handshakeを送ります。
void ClientConnection::StartConnecting()
{
    m_serverMapFingerprint = 0;
    connectFailureReason = CONNECT_FAILURE_REASON::NONE;
    handshakeElapsed = NetworkProtocol::ConnectionDuration{ 0 };
    if (!UserIdUtility::IsValid(m_userId))
    {
        return;
    }

    // この試行中の再送やIPv4/IPv6候補には同じnonceを使い、サーバーで1つの接続にまとめます。
    m_connectionNonce = CreateConnectionNonce();
    if (m_connectionNonce == 0)
    {
        return;
    }

    // 再接続時に前回のRTTやTick推定を持ち越さないよう、接続開始時に必ず初期化します。
    m_state = CLIENT_CONNECTION_STATE::CONNECTING;
    m_lastDisconnectReason = DISCONNECT_REASON::NONE;
    ResetConnectedState();
    SendHandshake();
}

// 接続前はHandshake再送、接続後は時刻推定・生存監視・Ping送信を進めます。
// 経過時間を加算し、接続中は定期再送、接続後はTick補正とPing送信を行い、無通信が続けば切断します。
void ClientConnection::Update(NetworkProtocol::ConnectionDuration _elapsedTime)
{
    if (_elapsedTime <= NetworkProtocol::ConnectionDuration{ 0 })
    {
        return;
    }

    if (m_state == CLIENT_CONNECTION_STATE::CONNECTING)
    {
        // GUIの有無にかかわらず、応答しない接続試行は10秒で終了する。
        handshakeElapsed += _elapsedTime;
        if (handshakeElapsed >= std::chrono::seconds{ 10 })
        {
            connectFailureReason = CONNECT_FAILURE_REASON::NO_RESPONSE;
            Disconnect(DISCONNECT_REASON::TIMEOUT, false);
            return;
        }
        // Ackが届かないUnreliableなHandshakeを、定期再送して接続確立まで継続します。
        m_retryElapsedTime += _elapsedTime;
        if (m_retryElapsedTime >= HANDSHAKE_RETRY_INTERVAL)
        {
            // 間隔を越えた余りだけ残します。この分岐は1回のUpdateにつき最大1回のHandshakeを送ります。
            m_retryElapsedTime %= HANDSHAKE_RETRY_INTERVAL;
            SendHandshake();
        }
        return;
    }

    if (m_state != CLIENT_CONNECTION_STATE::CONNECTED)
    {
        return;
    }

    m_connectionElapsedTime += _elapsedTime;
    m_pingElapsedTime += _elapsedTime;
    m_timeSinceLastServerPacket += _elapsedTime;

    // 推定Tickはローカル時間で進め、Pongで得た差分だけを速度制限付きで徐々に補正します。
    // 瞬間的な補正による表示時刻の飛びを避けるためです。
    const double elapsedSeconds = static_cast<double>(_elapsedTime.count()) / 1'000'000.0;
    const double normalTickAdvance = elapsedSeconds * SERVER_TICK_RATE;
    const double maximumCorrection = elapsedSeconds * MAX_SERVER_TICK_CORRECTION_RATE;
    // 例: 目標より2Tick遅れていても、1フレームに許された補正量だけを加算します。
    // 残りの誤差は次フレームへ持ち越し、表示や補間の基準時刻が急に飛ぶのを避けます。
    double correction = std::clamp(
        m_remainingServerTickCorrection,
        -maximumCorrection,
        maximumCorrection);
    // 推定値を後退させず、先行時は通常進行を減速させて収束させます。
    if (correction < -normalTickAdvance)
    {
        correction = -normalTickAdvance;
    }
    m_estimatedServerTick += normalTickAdvance + correction;
    m_remainingServerTickCorrection -= correction;

    if (m_timeSinceLastServerPacket >= NetworkProtocol::CONNECTION_TIMEOUT)
    {
        // 受信が途絶えた接続は、サーバー通知を待たずローカルで終了します。
        Disconnect(DISCONNECT_REASON::TIMEOUT, false);
        return;
    }

    while (m_pingElapsedTime >= NetworkProtocol::PING_INTERVAL)
    {
        // 大きなフレーム時間でも、経過したPing間隔ごとに送信します。
        m_pingElapsedTime -= NetworkProtocol::PING_INTERVAL;
        SendPing();
    }
}

/**
 * @brief 指定サーバーから届いた接続応答を処理します。
 * @details 拒否時は理由とマップ指紋を保持し、受理時はID・表示名・基準Tickを保存して接続済みに移ります。
 */
bool ClientConnection::HandlePacket(
    ClientId _source,
    PACKET_TYPE _packetType,
    std::span<const std::uint8_t> _payload)
{
    // 接続試行中に指定サーバーから届いた応答だけを扱い、無関係なパケットで状態が変わるのを防ぎます。
    if (m_state != CLIENT_CONNECTION_STATE::CONNECTING)
    {
        return false;
    }
    if (_source != m_serverClientId)
    {
        return false;
    }
    if (_packetType == PACKET_TYPE::PING)
    {
        // 入場前の回線測定は、接続候補から届いた8バイトの照合値をそのまま返す。
        // 接続確定やクライアント時計の更新はHandshakeAckを受理してから行う。
        constexpr std::size_t ADMISSION_PROBE_SIZE = 8;
        if (_payload.size() != ADMISSION_PROBE_SIZE)
        {
            return false;
        }
        m_transport.Send(m_serverClientId, PACKET_TYPE::PONG, DELIVERY_MODE::UNRELIABLE, _payload);
        return false;
    }
    if (_packetType == PACKET_TYPE::REJECT)
    {
        RejectMessage rejected;
        if (!RejectSerializer::Read(_payload, rejected))
        {
            return false;
        }
        switch (rejected.reason)
        {
        case REJECT_REASON::VERSION_MISMATCH:
            connectFailureReason = CONNECT_FAILURE_REASON::VERSION_MISMATCH;
            break;
        case REJECT_REASON::MAP_MISMATCH:
            connectFailureReason = CONNECT_FAILURE_REASON::MAP_MISMATCH;
            break;
        case REJECT_REASON::SERVER_FULL:
            connectFailureReason = CONNECT_FAILURE_REASON::SERVER_FULL;
            break;
        case REJECT_REASON::HIGH_LATENCY:
            connectFailureReason = CONNECT_FAILURE_REASON::HIGH_LATENCY;
            break;
        }
        m_serverMapFingerprint = rejected.serverFingerprint;
        Logger::Error(std::format("[ClientConnection] Rejected: reason={} version={} client={:016x} server={:016x}",
            static_cast<unsigned>(rejected.reason), rejected.serverVersion,
            m_expectedMapFingerprint, m_serverMapFingerprint));
        Disconnect(DISCONNECT_REASON::PROTOCOL_ERROR, false);
        return false;
    }
    if (_packetType != PACKET_TYPE::HANDSHAKE_ACK)
    {
        return false;
    }

    // 本文全体の検証が成功してから、割当ID・表示名・時刻の確定へ進みます。
    HandshakeAck handshakeAck;
    if (!HandshakeSerializer::ReadAck(_payload, handshakeAck))
    {
        return false;
    }

    // 割当IDと差分SnapshotのストリームIDを先に保存し、サーバーとマップが一致したら接続確定へ進む。
    m_clientId = handshakeAck.m_assignedClientId;
    m_serverMapFingerprint = handshakeAck.m_mapFingerprint;
    m_snapshotStreamId = handshakeAck.m_snapshotStreamId;
    if (m_expectedMapFingerprint != 0)
    {
        if (handshakeAck.m_mapFingerprint != m_expectedMapFingerprint)
        {
            connectFailureReason = CONNECT_FAILURE_REASON::MAP_MISMATCH;
            Logger::Error(std::format("[ClientConnection] Map mismatch: client={:016x} server={:016x}",
                m_expectedMapFingerprint, m_serverMapFingerprint));
            // サーバーには割り当て済みの接続を閉じるよう通知し、クライアントの同期開始は取り消す。
            m_state = CLIENT_CONNECTION_STATE::CONNECTED;
            Disconnect(DISCONNECT_REASON::PROTOCOL_ERROR, true);
            return false;
        }
    }
    m_assignedUserName = handshakeAck.m_assignedUserName;
    m_serverTick = handshakeAck.m_serverTick;
    m_estimatedServerTick = static_cast<double>(handshakeAck.m_serverTick);
    m_remainingServerTickCorrection = 0.0;
    m_retryElapsedTime = NetworkProtocol::ConnectionDuration{ 0 };
    m_connectionElapsedTime = NetworkProtocol::ConnectionDuration{ 0 };
    m_pingElapsedTime = NetworkProtocol::ConnectionDuration{ 0 };
    m_timeSinceLastServerPacket = NetworkProtocol::ConnectionDuration{ 0 };
    m_state = CLIENT_CONNECTION_STATE::CONNECTED;
    return true;
}

// 現在の接続状態を取得する関数
// 未接続・接続試行中・接続済みを表す内部状態を返します。
CLIENT_CONNECTION_STATE ClientConnection::GetState() const { return m_state; }
// サーバー割当のクライアントIDを取得する関数
// HandshakeAckから保存したIDを返します。接続状態の初期化時は無効IDです。
ClientId ClientConnection::GetClientId() const { return m_clientId; }

/**
 * @brief 未接続時だけ次回Handshakeで要求する表示名を設定します。
 * @details 未接続時だけ前後の空白を除いて名前を検証し、次回Handshakeの要求名として保存します。
 */
bool ClientConnection::SetUserName(const std::string& _userName)
{
    if (m_state != CLIENT_CONNECTION_STATE::DISCONNECTED)
    {
        return false;
    }

    const std::string normalizedUserName = UserNamePolicy::NormalizeRequestedName(_userName);
    if (!UserNamePolicy::ValidateRequestedName(normalizedUserName))
    {
        return false;
    }

    m_requestedUserName = normalizedUserName;
    m_assignedUserName = "Player";
    return true;
}

// 接続に使用する利用者IDを設定する関数
// 未接続かつ有効なUserIdの場合だけ、IDとゲスト区分を保存します。
bool ClientConnection::SetIdentity(const UserId& _userId, bool _isGuest)
{
    if (m_state != CLIENT_CONNECTION_STATE::DISCONNECTED
        || !UserIdUtility::IsValid(_userId))
    {
        return false;
    }

    m_userId = _userId;
    m_isGuest = _isGuest;
    return true;
}

// 利用者の識別子を取得する関数
// Handshakeに使用するUserIdを参照で返します。接続ごとのClientIdとは別の値です。
const UserId& ClientConnection::GetUserId() const
{
    return m_userId;
}

// ゲスト接続かを取得する関数
// Handshakeで申告するゲスト区分の保存値を返します。
bool ClientConnection::IsGuest() const
{
    return m_isGuest;
}

/**
 * @brief 接続状態に対応する要求名またはサーバー割当名を返します。
 * @details 接続済みならサーバー割当名、それ以外なら次の接続で要求する名前を返します。
 */
const std::string& ClientConnection::GetPlayerName() const
{
    if (m_state == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        return m_assignedUserName;
    }
    return m_requestedUserName;
}
// 最後に取得したサーバーTickを返す関数
// HandshakeAckまたはPongから保存したTickを返します。時間経過による推定は加えません。
std::uint32_t ClientConnection::GetServerTick() const { return m_serverTick; }

// Ping/Pongで同期した基準から現在のサーバーTickを推定する関数
// 時間更新で進めた推定Tickを0以上に制限し、整数Tickへ変換して返します。
std::uint32_t ClientConnection::GetEstimatedServerTick() const
{
    return static_cast<std::uint32_t>((std::max)(0.0, m_estimatedServerTick));
}

/**
 * @brief Snapshot統計で使用するサーバー送信間隔を設定します。
 * @details 0または現在と同じ値は無視し、変更時は送信間隔とSnapshot受信統計を初期化します。
 * @param[in] _snapshotIntervalTicks サーバーがSnapshotを送る固定Tick間隔です。
 */
void ClientConnection::SetSnapshotIntervalTicks(std::uint32_t _snapshotIntervalTicks)
{
    if (_snapshotIntervalTicks == 0 || _snapshotIntervalTicks == m_snapshotIntervalTicks)
    {
        return;
    }

    m_snapshotIntervalTicks = _snapshotIntervalTicks;
    m_snapshotStatistics = SnapshotStatistics{};
}

/**
 * @brief Snapshot統計で使用している送信間隔を取得します。
 * @details 欠損数や到着間隔の推定に使っているSnapshot送信間隔をTick単位で返します。
 * @return Snapshot送信間隔です。
 */
std::uint32_t ClientConnection::GetSnapshotIntervalTicks() const
{
    return m_snapshotIntervalTicks;
}

// 呼び出し側で内容を検証したサーバーパケットだけを通知し、無効な受信でタイムアウトを延長しません。
// 接続済みの場合だけ最終受信からの経過時間を0へ戻し、タイムアウト判定を更新します。
void ClientConnection::NotifyValidServerPacket()
{
    if (m_state == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        m_timeSinceLastServerPacket = NetworkProtocol::ConnectionDuration{ 0 };
    }
}

// 送信履歴に対応するPongからRTTを測り、サーバーTickの補正目標を更新します。
// 送信履歴に一致する応答からRTT中央値を求め、サーバーTickに半RTTを加えた値を補正目標にします。
bool ClientConnection::HandlePong(ClientId _source, std::span<const std::uint8_t> _payload)
{
    if (m_state != CLIENT_CONNECTION_STATE::CONNECTED || _source != m_serverClientId)
    {
        return false;
    }

    PingPongMessage pong;
    if (!ConnectionControlSerializer::ReadPingPong(_payload, pong))
    {
        return false;
    }

    // 送信履歴と一致するPongだけを受理する。
    const auto pingIt = std::find_if(
        m_pendingPings.begin(),
        m_pendingPings.end(),
        [&pong](const PendingPing& _ping)
        {
            return _ping.m_timestampMilliseconds == pong.m_timestampMilliseconds;
        });
    if (pingIt == m_pendingPings.end())
    {
        return false;
    }

    // 自分の送信時刻からの経過時間で往復時間を求め、相手の時計との絶対時刻の差を混ぜないようにします。
    const auto latest = std::chrono::duration_cast<std::chrono::milliseconds>(
        m_connectionElapsedTime - pingIt->m_sentAt);
    // 応答済みの照合履歴を消し、同じPongが重複して届いてもRTTへ二重に数えないようにします。
    m_pendingPings.erase(pingIt);
    m_latestRtt = latest;
    if (m_rttSamples.size() == RTT_SAMPLE_COUNT)
    {
        m_rttSamples.pop_front();
    }
    m_rttSamples.push_back(latest);

    // 直近サンプルの中央値を採用し、単発の遅延スパイクをTick同期へ反映しにくくします。
    std::vector<std::chrono::milliseconds> sortedSamples(
        m_rttSamples.begin(),
        m_rttSamples.end());
    std::sort(sortedSamples.begin(), sortedSamples.end());
    m_smoothedRtt = sortedSamples[sortedSamples.size() / 2];
    m_hasRtt = true;

    if (pong.m_serverTick != 0)
    {
        m_serverTick = pong.m_serverTick;
        // Pong生成時刻から半RTT後を現在時刻とみなし、サーバーTickの目標値を作ります。
        // 往路と復路がほぼ同じ遅延という仮定で半RTTを足します。非対称な回線では推定誤差が残ります。
        const double targetTick = static_cast<double>(pong.m_serverTick)
            + static_cast<double>(m_smoothedRtt.count())
                * SERVER_TICK_RATE / 2000.0;
        const double tickError = targetTick - m_estimatedServerTick;
        if (tickError >= SERVER_TICK_RESYNC_THRESHOLD)
        {
            // フレーム停止後の大きな遅れは、毎秒の補正上限では解消に十数秒かかり命中判定を狂わせます。
            // 進む方向だけ即時に合わせるため、推定Tickは後退しません。
            m_estimatedServerTick = targetTick;
            m_remainingServerTickCorrection = 0.0;
        }
        else
        {
            m_remainingServerTickCorrection = tickError;
        }
    }

    NotifyValidServerPacket();
    return true;
}

// サーバーの切断通知を処理する関数
// 接続先と本文を検証し、受け取った理由で切断します。通知元への再通知は行いません。
bool ClientConnection::HandleDisconnect(ClientId _source, std::span<const std::uint8_t> _payload)
{
    if (m_state != CLIENT_CONNECTION_STATE::CONNECTED || _source != m_serverClientId)
    {
        return false;
    }

    DisconnectMessage message;
    if (!ConnectionControlSerializer::ReadDisconnect(_payload, message))
    {
        return false;
    }

    Disconnect(message.m_reason, false);
    return true;
}

// クライアント側の接続を終了する関数
// 必要ならサーバーへ理由を通知し、未接続状態へ移ってID・時計・通信統計を初期化します。
void ClientConnection::Disconnect(DISCONNECT_REASON _reason, bool _notifyServer)
{
    if (_reason == DISCONNECT_REASON::NONE || m_state == CLIENT_CONNECTION_STATE::DISCONNECTED)
    {
        return;
    }

    if (_notifyServer && m_state == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        // 接続済みの場合だけ相手へ理由を通知し、未接続時の不要な送信を避けます。
        SendDisconnect(_reason);
    }

    m_lastDisconnectReason = _reason;
    m_state = CLIENT_CONNECTION_STATE::DISCONNECTED;
    ResetConnectedState();
}

// RTT計測済みか確認する関数
// 送信履歴と一致するPongを受理してRTTを記録したかを返します。
bool ClientConnection::HasRtt() const { return m_hasRtt; }
// 直近の往復通信時間を取得する関数
// 最後に受理したPongの送信から受信までの時間をミリ秒で返します。
std::chrono::milliseconds ClientConnection::GetLatestRtt() const { return m_latestRtt; }
// 平滑化した往復通信時間を取得する関数
// 保存した直近RTTサンプルの中央値をミリ秒で返します。
std::chrono::milliseconds ClientConnection::GetSmoothedRtt() const { return m_smoothedRtt; }
// サーバーの無通信時間を取得する関数
// 有効パケットの受信通知からUpdateで積算した経過時間を返します。
NetworkProtocol::ConnectionDuration ClientConnection::GetTimeSinceLastServerPacket() const { return m_timeSinceLastServerPacket; }
// 最後の切断理由を取得する関数
// 切断時に保存した理由を返します。新しい接続試行を始めるとNoneへ戻ります。
DISCONNECT_REASON ClientConnection::GetLastDisconnectReason() const { return m_lastDisconnectReason; }

// Snapshot受信の統計を更新する関数
// 新しいTickだけを数え、Tick差から欠損数、実到着間隔から最大間隔と平滑化ジッターを更新します。
void ClientConnection::NotifyWorldSnapshot(std::uint32_t _snapshotTick)
{
    if (m_state != CLIENT_CONNECTION_STATE::CONNECTED
        || _snapshotTick == 0
        || (m_snapshotStatistics.m_hasTiming && _snapshotTick <= m_snapshotStatistics.m_lastTick))
    {
        return;
    }

    // 新しいTickだけを集計します。順序逆転で遅れて届いた古いSnapshotは、上の条件で統計からも除きます。
    ++m_snapshotStatistics.m_receivedCount;

    if (m_snapshotStatistics.m_hasTiming)
    {
        const std::uint32_t tickDifference = _snapshotTick - m_snapshotStatistics.m_lastTick;
        const std::uint32_t expectedSnapshotCount =
            tickDifference / m_snapshotIntervalTicks;
        if (expectedSnapshotCount > 1)
        {
            // 送信Tick間隔から、今回までに届くはずだったSnapshot数を逆算します。
            m_snapshotStatistics.m_lostCount += expectedSnapshotCount - 1;
        }

        // サーバーTick差から期待する送信間隔を求め、実際の到着間隔との差を揺らぎとして計測します。
        const auto expectedInterval = std::chrono::duration_cast<
            NetworkProtocol::ConnectionDuration>(
                std::chrono::duration<double>(
                    static_cast<double>(tickDifference) / SERVER_TICK_RATE));
        m_snapshotStatistics.m_latestInterval =
            m_connectionElapsedTime - m_snapshotStatistics.m_lastArrivalTime;
        m_snapshotStatistics.m_maximumInterval = (std::max)(
            m_snapshotStatistics.m_maximumInterval,
            m_snapshotStatistics.m_latestInterval);
        NetworkProtocol::ConnectionDuration intervalDifference;
        if (m_snapshotStatistics.m_latestInterval > expectedInterval)
        {
            intervalDifference = m_snapshotStatistics.m_latestInterval - expectedInterval;
        }
        else
        {
            intervalDifference = expectedInterval - m_snapshotStatistics.m_latestInterval;
        }
        // 到着間隔とTickから期待する間隔との差を1/16ずつ反映し、単発の揺らぎを平滑化します。
        m_snapshotStatistics.m_jitter +=
            (intervalDifference - m_snapshotStatistics.m_jitter) / 16;
    }

    // 今回のTickと到着時刻を保存し、次の新しいSnapshotの欠損・到着間隔計算の基準にします。
    m_snapshotStatistics.m_lastTick = _snapshotTick;
    m_snapshotStatistics.m_lastArrivalTime = m_connectionElapsedTime;
    m_snapshotStatistics.m_hasTiming = true;
}

// 集計済みのSnapshot受信数を返す関数
// 新しいTickとして受理した件数を返し、古いTickや重複受信は含めません。
std::uint64_t ClientConnection::GetSnapshotReceivedCount() const
{
    return m_snapshotStatistics.m_receivedCount;
}

// 推定したSnapshot欠損数を返す関数
// 受信Tickの間隔と設定送信間隔から不足すると判断した累計件数を返します。
std::uint64_t ClientConnection::GetSnapshotLostCount() const
{
    return m_snapshotStatistics.m_lostCount;
}

// Snapshotの推定欠損率を取得する関数
// 欠損数を受信数と欠損数の合計で割って百分率にし、合計0なら0を返します。
double ClientConnection::GetSnapshotLossRatePercent() const
{
    const std::uint64_t totalCount =
        m_snapshotStatistics.m_receivedCount + m_snapshotStatistics.m_lostCount;
    if (totalCount == 0)
    {
        return 0.0;
    }
    return static_cast<double>(m_snapshotStatistics.m_lostCount) * 100.0
        / static_cast<double>(totalCount);
}

// 直近のSnapshot到着間隔を取得する関数
// 受信統計に保存した、連続する新しいSnapshotの実到着時間差を返します。
NetworkProtocol::ConnectionDuration ClientConnection::GetLatestSnapshotInterval() const
{
    return m_snapshotStatistics.m_latestInterval;
}

// Snapshot到着間隔の揺らぎを取得する関数
// 期待間隔と実到着間隔の差を1/16ずつ反映した、平滑化済みの値を返します。
NetworkProtocol::ConnectionDuration ClientConnection::GetSnapshotJitter() const
{
    return m_snapshotStatistics.m_jitter;
}

// セッション中に観測したSnapshot到着間隔の最大値を取得する関数
// 受信統計の最大到着間隔を返します。統計の初期化時には0へ戻ります。
NetworkProtocol::ConnectionDuration ClientConnection::GetMaximumSnapshotInterval() const
{
    return m_snapshotStatistics.m_maximumInterval;
}

/**
 * @brief 要求表示名を含むHandshakeをサーバーへ送信します。
 * @details 通信版・要求名・UserId・ゲスト区分・接続nonceを直列化し、Unreliableで接続先へ送ります。
 */
bool ClientConnection::SendHandshake()
{
    ByteWriter writer;
    if (!HandshakeSerializer::Write(
        writer, Handshake{ m_protocolVersion, m_requestedUserName, m_userId, m_isGuest, m_connectionNonce }))
    {
        return false;
    }
    m_transport.Send(m_serverClientId, PACKET_TYPE::HANDSHAKE, DELIVERY_MODE::UNRELIABLE, writer.GetBuffer());
    return true;
}

/**
 * @brief 新しい接続試行を識別するnonceを生成します。
 * @details GUID末尾8バイトから64bit値を作り、0なら再生成し、GUID生成失敗時は0を返します。
 * @return 0以外の生成済みnonce、生成失敗時は0を返します。
 */
std::uint64_t ClientConnection::CreateConnectionNonce() const
{
    std::uint64_t nonce = 0;
    do
    {
        GUID guid{};
        if (FAILED(CoCreateGuid(&guid)))
        {
            return 0;
        }

        nonce = 0;
        for (std::size_t index = 0; index < 8; ++index)
        {
            nonce = (nonce << 8) | guid.Data4[index];
        }
    }
    while (nonce == 0);

    return nonce;
}

// RTT計測用のPingを送信する関数
// 接続経過時間を本文へ入れ、照合用の送信時刻を件数上限付きで保存してUnreliableで送ります。
bool ClientConnection::SendPing()
{
    const auto elapsedMilliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(m_connectionElapsedTime).count();
    const auto timestamp = static_cast<std::uint32_t>(elapsedMilliseconds);
    ByteWriter writer;
    if (!ConnectionControlSerializer::WritePingPong(
        writer,
        PingPongMessage{ timestamp, 0 }))
    {
        return false;
    }

    if (m_pendingPings.size() == MAX_PENDING_PINGS)
    {
        // 応答しない古いPingを捨て、照合用履歴の上限を固定します。
        m_pendingPings.pop_front();
    }
    m_pendingPings.push_back(PendingPing{ timestamp, m_connectionElapsedTime });
    m_transport.Send(m_serverClientId, PACKET_TYPE::PING, DELIVERY_MODE::UNRELIABLE, writer.GetBuffer());
    return true;
}

// 切断理由をサーバーへ通知する関数
// 切断理由を直列化してReliableへ渡します。直後のプロセス終了までに届く保証はありません。
bool ClientConnection::SendDisconnect(DISCONNECT_REASON _reason)
{
    ByteWriter writer;
    if (!ConnectionControlSerializer::WriteDisconnect(writer, DisconnectMessage{ _reason }))
    {
        return false;
    }
    // ACKが届くまで再送できるようReliableへ積みます。ただし直後にプロセスが終了すれば到着は保証されません。
    m_transport.Send(m_serverClientId, PACKET_TYPE::DISCONNECT, DELIVERY_MODE::RELIABLE, writer.GetBuffer());
    return true;
}

/**
 * @brief サーバーから割り当てられた表示名を含む接続状態を初期化します。
 * @details 割当ID・表示名・通信タイマー・RTT履歴・推定Tick・Snapshot統計を初期値へ戻します。
 */
void ClientConnection::ResetConnectedState()
{
    m_clientId = INVALID_CLIENT_ID;
    m_assignedUserName = "Player";
    m_serverTick = 0;
    m_snapshotStreamId = 0;
    m_retryElapsedTime = NetworkProtocol::ConnectionDuration{ 0 };
    m_connectionElapsedTime = NetworkProtocol::ConnectionDuration{ 0 };
    m_pingElapsedTime = NetworkProtocol::ConnectionDuration{ 0 };
    m_timeSinceLastServerPacket = NetworkProtocol::ConnectionDuration{ 0 };
    // 前の接続のPongが、新しい接続のRTTサンプルとして照合されないよう送信履歴と計測値を消します。
    m_pendingPings.clear();
    m_latestRtt = std::chrono::milliseconds{ 0 };
    m_smoothedRtt = std::chrono::milliseconds{ 0 };
    m_rttSamples.clear();
    m_hasRtt = false;
    // 時刻推定とSnapshot統計も初期化し、再接続後のAckと受信間隔から計測し直します。
    m_estimatedServerTick = 0.0;
    m_remainingServerTickCorrection = 0.0;
    m_snapshotStatistics = SnapshotStatistics{};
    m_snapshotIntervalTicks = DEFAULT_SNAPSHOT_INTERVAL_TICKS;
}

// 通常画面には内部指紋を載せず、利用者が対処できる理由だけを返す。
const char* ClientConnection::GetConnectFailureMessage(CONNECT_FAILURE_REASON _reason)
{
    switch (_reason)
    {
    case CONNECT_FAILURE_REASON::MAP_MISMATCH:
        return "サーバーとマップまたはプレイヤー体格設定が異なります。クライアントを更新してください。";
    case CONNECT_FAILURE_REASON::VERSION_MISMATCH:
        return "クライアントとサーバーのバージョンが異なります。クライアントを更新してください。";
    case CONNECT_FAILURE_REASON::SERVER_FULL:
        return "サーバーが満員です。時間をおいて再度参加してください。";
    case CONNECT_FAILURE_REASON::HIGH_LATENCY:
        return "対戦サーバーとの通信遅延が大きいため参加できません。回線の状態を確認して再度参加してください。";
    case CONNECT_FAILURE_REASON::NO_RESPONSE:
        return "サーバーから応答がありません。サーバーが停止中か、クライアントとサーバーのバージョンが異なる可能性があります。";
    default:
        return "サーバーへの接続に失敗しました。";
    }
}
