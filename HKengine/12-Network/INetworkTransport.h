#pragma once

#include <cstdint>// uint16_t, uint32_t
#include <cstddef>// std::size_t
#include <functional>// std::function
#include <span>//span

#include "01-Core/ClientId.h"
#include "NetworkEndpoint.h"
#include "NetworkProtocol.h"
#include "Packet/PacketType.h"

/**
 * @brief PacketTypeごとの配送方式と、その方式を選ぶ理由です。
 *
 * | メッセージ | 配送方式 | 理由 |
 * |---|---|---|
 * | Chat / Disconnect / RuntimeNetworkSettings | Reliable | 欠損すると意味が失われる低頻度の通知です。 |
 * | PlayerKilled | Reliable | キルログは後続Snapshotから復元できず、欠落すると撃破の事実が消えるためです。 |
 * | Handshake / HandshakeAck | Unreliable + 自前再送 | Reliableの通番空間を確立する前の通信です。 |
 * | PlayerCommand | Unreliable | 最新入力が次の送信で上書きされ、古い入力の再送は遅延を増やします。 |
 * | WorldSnapshot | Unreliable | 状態の最新版を次回Snapshotで復旧でき、古いSnapshotの再送は逆効果です。 |
 * | ProjectileSpawn / ProjectileImpact / DamageApplied | Unreliable | 結果が次のWorldSnapshotへ反映される一時的な表示通知です。DamageAppliedのHPはWorldSnapshotが状態として運びます。 |
 * | Ping / Pong | Unreliable | RTT・活動監視用で、古い計測値の到達保証は不要です。 |
 *
 * 特にPlayerCommandとWorldSnapshotをReliableにしてはいけません。前者は古い
 * 入力を順番どおり適用すると操作遅延になり、後者は古い状態を保証して届けると
 * 最新状態への追従を遅らせるためです。
 */

/**
 * @brief ネットワーク送信の配送方式を表す列挙型です。
 */
enum class DELIVERY_MODE
{
    RELIABLE,   //!< Reliable送信です。パケットの順序や到達を保証します。
	UNRELIABLE, //!< Unreliable送信です。パケットの順序や到達を保証しません。
};

/**
 * @brief Transport内部で発生した上位通知の種類です。
 */
enum class NETWORK_TRANSPORT_EVENT_TYPE
{
    RELIABLE_BACKLOG_OVERFLOW,
    ENDPOINT_CONFIRMED,
};

/**
 * @brief Transport内部イベントの通知内容です。
 */
struct NetworkTransportEvent
{
    NETWORK_TRANSPORT_EVENT_TYPE m_type = NETWORK_TRANSPORT_EVENT_TYPE::RELIABLE_BACKLOG_OVERFLOW;
    ClientId m_clientIdValue = INVALID_CLIENT_ID;
    NetworkEndpoint m_endpoint;
};

/**
 * @brief Reliable/Unreliableの意味で送受信を扱うTransport抽象クラスです。
 *
 * 通信処理は、上位の接続・ゲーム処理 → ReliableTransport → UdpTransportの順に渡します。
 * ReliableTransportが再送と順序制御、UdpTransportが実際のUDP送受信を担当します。
 * 通信障害を試す場合は、その間にLossyTransportを挟みます。
 * Serializerは各メッセージをバイト列へ変換し、Transportはそのバイト列を運びます。
 *
 * PollReceiveはその呼び出し中に受信コールバックを実行します。
 * payloadやremoteEndpointの参照を後で使う場合は、コールバック内でコピーしてください。
 * Updateは受信処理の代わりではなく、再送などの時間管理を進めるために別途呼びます。
 */
class INetworkTransport
{
public:
    /**
 * @brief 受信パケットを処理するコールバック型です。
 * @param[in] _source 送信元クライアントIDです。
 * @param[in] _remoteEndpoint 送信元エンドポイントです。
 * @param[in] _packetType パケットの種類です。
 * @param[in] _payload 受信したペイロードです。
 */
    using ReceiveCallback = std::function<void(
        ClientId _source,
        const NetworkEndpoint& _remoteEndpoint,
        PACKET_TYPE _packetType,
        std::span<const std::uint8_t> _payload)>;

    /**
     * @brief ReliableAckを含む受信パケットのコールバック型です。
     * @param[in] _source 送信元クライアントIDです。
     * @param[in] _remoteEndpoint 送信元エンドポイントです。
     * @param[in] _packetType パケットの種類です。
     * @param[in] _payload 受信したペイロードです。
     * @param[in] _reliableAck 送信元が連続して処理済みのReliable通番です（自分の送信分への受信確認）。
     */
    using ReceiveCallbackWithAck = std::function<void(
        ClientId _source,
        const NetworkEndpoint& _remoteEndpoint,
        PACKET_TYPE _packetType,
        std::span<const std::uint8_t> _payload,
        std::uint16_t _reliableAck)>;

public:
    /**
     * @brief INetworkTransportを破棄します。
     * @details 仮想デストラクターにより基底ポインターから派生Transportも破棄でき、基底側の追加処理はありません。
     */
    virtual ~INetworkTransport() = default;

    /**
 * @brief 指定クライアントへパケットを送信します。
 * @details 宛先・種類・配送方式・本文を実装先へ渡す契約で、実際の送信方法は各Transportが定義します。
 * @param[in] _destination 送信先クライアントIDです。
 * @param[in] _packetType パケットの種類です。
 * @param[in] _mode 配送方式です。
 * @param[in] _payload 送信するペイロードです。
 */
    virtual void Send(
        ClientId _destination,
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload) = 0;

    /**
     * @brief 指定したReliableAckをヘッダーへ載せて送信します。
     * @param[in] _destination 送信先クライアントIDです。
     * @param[in] _packetType パケットの種類です。
     * @param[in] _mode 配送方式です。
     * @param[in] _payload 送信するペイロードです。
     * @param[in] _reliableAck ヘッダーへ載せるack通番です。
     * @note 既定実装は互換性のためackを使用せず通常送信へ委譲します。
     */
    virtual void SendWithAck(
        ClientId _destination,
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload,
        std::uint16_t _reliableAck)
    {
        (void)_reliableAck;
        Send(_destination, _packetType, _mode, _payload);
    }

    /**
     * @brief 受信済みパケットをまとめて処理します。
     * @details 実装先の受信待ちデータを取り出し、この呼び出し中に各パケットをコールバックへ通知する契約です。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     */
    virtual void PollReceive(const ReceiveCallback& _callback) = 0;

    /**
     * @brief ReliableAckを取り出せる形で受信済みパケットを処理します。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     * @note 既定実装は既存の4引数コールバックへack=0で委譲します。
     */
    virtual void PollReceiveWithAck(const ReceiveCallbackWithAck& _callback)
    {
        if (!_callback)
        {
            PollReceive({});
            return;
        }

        PollReceive(
            [&_callback](
                ClientId _source,
                const NetworkEndpoint& _remoteEndpoint,
                PACKET_TYPE _packetType,
                std::span<const std::uint8_t> _payload)
            {
                _callback(
                    _source,
                    _remoteEndpoint,
                    _packetType,
                    _payload,
                    0);
            });
    }

    /**
     * @brief 時間経過に依存する内部処理を進めます。
     * @param[in] _elapsedTime 前回呼び出しからの経過時間です。
     * @note 既定では何もしません。再送などを持つTransportだけが実装します。
     */
    virtual void Update(NetworkProtocol::ConnectionDuration _elapsedTime)
    {
        (void)_elapsedTime;
    }

    /**
     * @brief Transport内部イベントを1件取り出します。
     * @details 既定実装は出力を変更せずfalseを返します。イベントを持つTransportが上書きします。
     * @param[out] _outEvent 取り出したイベントの出力先です。
     * @return イベントを取り出せた場合はtrueを返します。
     */
    virtual bool PollEvent(NetworkTransportEvent& _outEvent)
    {
        (void)_outEvent;
        return false;
    }

    /**
     * @brief 指定相手へ未確認で残っているReliable件数を取得します。
     * @details 既定実装は相手IDによらず0を返します。Reliableを管理するTransportが件数取得を上書きします。
     * @param[in] _clientId 件数を取得する相手のClientIdです。
     * @return 未確認件数です。
     */
    virtual std::size_t GetPendingReliableCount(ClientId _clientId) const
    {
        (void)_clientId;
        return 0;
    }

    /**
     * @brief ClientIdと通信先エンドポイントを関連付けます。
     * @details 送信時にClientIdから宛先を引けるよう、IDとIP・ポートの対応を実装先へ登録します。
     * @param[in] _clientId 登録するクライアントIDです。
     * @param[in] _endpoint 登録する通信先エンドポイントです。
     * @return 登録に成功した場合はtrueを返します。
     */
    virtual bool RegisterEndpoint(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) = 0;

    /**
     * @brief ClientIdへ未確定の通信先候補を追加します。
     * @param[in] _clientId 候補を追加するクライアントIDです。
     * @param[in] _endpoint 追加する通信先エンドポイントです。
     * @return 追加に成功した場合はtrueを返します。
     * @note 既存実装との互換性のため、既定では即時登録へ委譲します。
     */
    virtual bool AddEndpointCandidate(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint)
    {
        return RegisterEndpoint(_clientId, _endpoint);
    }

    /**
     * @brief ClientIdが所有するエンドポイント対応を解除する。
     * @details 指定IDに紐づく通信先を実装先で解除し、解除できたかを返す契約です。
     */
    virtual bool UnregisterEndpoint(ClientId _clientId) = 0;


};
