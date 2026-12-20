//このコードは、
// ネットワークトランスポートのインターフェースと、
// その実装の一つであるNullTransportクラスを定義しています。
// NullTransportは、実際のネットワーク通信を行わず、
// ローカルで完結する用途（例えば、ゲーム内でのテストやシミュレーション）に使用されます。

#pragma once
#include "INetworkTransport.h"

#include <cstdint>

// 何もしないTransport。ローカル完結（HKGame）で使う。
class NullTransport final : public INetworkTransport
{
public:
    // 通信を行わない送信処理です。
    // 渡された宛先・種類・本文を使用せず、そのまま終了します。
    void Send(
        ClientId _destination,
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload) override;

    /**
   　 * @brief NullTransportではエンドポイントを登録しません。
   　 * @details 通信先を保持しないため、引数を使用せず常にfalseを返します。
    　* @param[in] _clientId 登録対象のクライアントIDです。
    　* @param[in] _endpoint 登録対象のエンドポイントです。
    　* @return 常にfalseを返します。
   　 */
    bool RegisterEndpoint(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    // 通信先候補の追加要求を受ける関数
    // 候補を保存する処理は行わず、常にfalseを返します。
    bool AddEndpointCandidate(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    // 通信先の解除要求を受ける関数
    // 登録情報を持たないため、指定IDによらずfalseを返します。
    bool UnregisterEndpoint(ClientId _clientId) override;

    // 通信を行わない受信処理です。
    // 受信データを生成せず、渡されたコールバックも呼び出しません。
    void PollReceive(const ReceiveCallback& _callback) override;


};
