//このファイルは、
// プロセス内でTransport送受信を検証するためのループバックTransportを定義しています。
// LoopbackTransportクラスは、INetworkTransportインターフェースを実装しており、
// 送信先となる対向Transportを設定し、パケットを送信および受信する機能を提供します。

#pragma once

#include <cstdint>// uint8_t, uint16_t, uint32_t
#include <queue>// std::queue 
#include <vector>// std::vector

#include "INetworkTransport.h"
#include "Packet/PacketType.h"

/**
 * @brief プロセス内でTransport送受信を検証するためのループバックTransportです。
 */
class LoopbackTransport final : public INetworkTransport
{
public:
    /**
     * @brief 送信先となる対向Transportを設定します。
     * @details 相手Transportへの非所有ポインターを保存し、以降の送信先に使います。
     * @param[in,out] _peer 対向Transportです。
     */
    void ConnectPeer(LoopbackTransport& _peer);

    /**
    * @brief 指定クライアントへパケットを送信します。
    * @details ACK値を0としてSendWithAckへ渡し、同じ送信条件で処理します。
    * @param[in] _destination 送信先クライアントIDです。
    * @param[in] _packetType パケットの種類です。
    * @param[in] _mode 配送方式です。
    * @param[in] _payload 送信するペイロードです。
    */
    void Send(
        ClientId _destination,
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload) override;

    /**
     * @brief ReliableAckを保持して対向Transportへパケットを送信します。
     * @details 宛先IDと接続相手を確認し、本文とACKを相手の受信キューへコピーします。
     * @param[in] _destination 送信先クライアントIDです。
     * @param[in] _packetType パケットの種類です。
     * @param[in] _mode 配送方式です。
     * @param[in] _payload 送信するペイロードです。
     * @param[in] _reliableAck 送信するack通番です。
     */
    void SendWithAck(
        ClientId _destination,
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload,
        std::uint16_t _reliableAck) override;

    /**
    * @brief 接続済みの対向TransportにClientIdを登録します。
    * @details 相手の存在とIDを検証し、別IDで登録済みなら拒否します。IP情報は使いません。
    * @param[in] _clientId 対向Transportを表すクライアントIDです。
    * @param[in] _endpoint Loopbackでは使用しないエンドポイントです。
    * @return 登録に成功した場合はtrueを返します。
    */
    bool RegisterEndpoint(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    // 実経路はConnectPeerで決まる1相手だけなので、IP候補の追加もClientIdの登録へまとめます。
    // RegisterEndpointへ委譲し、ConnectPeerで結んだ相手にClientIdを対応付けます。
    bool AddEndpointCandidate(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    // 接続相手のID登録を解除する関数
    // 指定IDが登録中の相手と一致する場合だけ、登録IDを無効値へ戻します。
    bool UnregisterEndpoint(ClientId _clientId) override;

    /**
     * @brief 受信済みパケットをまとめて処理します。
     * @details PollReceiveWithAckに渡すコールバックを包み、本文などの4引数だけを転送します。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     */
    void PollReceive(const ReceiveCallback& _callback) override;

    /**
     * @brief ReliableAckを含めて受信済みパケットを処理します。
     * @details キューから1件ずつ取り出して本文とACKを通知します。通知先がなければ保持します。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     */
    void PollReceiveWithAck(const ReceiveCallbackWithAck& _callback) override;

    /**
     * @brief 受信キューに残っているパケット数を取得します。
     * @details 受信キューに残っているパケット数を返し、キューは消費しません。
     * @return 受信キューのパケット数を返します。
     */
    std::size_t GetPendingReceiveCount() const;

private:
    struct QueuedPacket
    {
        PACKET_TYPE m_packetType = PACKET_TYPE::NONE;
        DELIVERY_MODE m_mode = DELIVERY_MODE::UNRELIABLE;
        std::uint16_t m_reliableAck = 0;
        std::vector<std::uint8_t> m_payload;
    };

private:

    /**
    * @brief 対向Transportからパケットを受信キューへ追加します
    * @details 本文を所有するバッファへコピーし、種類・配送方式・ACKとともにキュー末尾へ積みます。
    * @param[in] _packetType パケットの種類です。
    * @param[in] _mode 配送方式です。
    * @param[in] _payload 受信ペイロードです。
    */
    void EnqueueReceive(
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload,
        std::uint16_t _reliableAck);

private:
    ClientId m_peerClientId = INVALID_CLIENT_ID;
    LoopbackTransport* m_peer = nullptr;
    std::queue<QueuedPacket> m_receiveQueue;
};
