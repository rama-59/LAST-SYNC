#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <queue>
#include <unordered_map>

#include "12-Network/INetworkTransport.h"
#include "12-Network/Reliable/ReliableChannel.h"

/**
 * @brief ReliableChannelを相手ごとに保持してINetworkTransportへ合成するデコレータです。
 * @details 下位Transportはパケットの配送とackヘッダーの運搬を担い、このクラスはそのackを用いて
 *          Reliableバックログの再送・解放・順序どおりの上位通知を実現します。
 */
class ReliableTransport final : public INetworkTransport
{
public:
    inline static constexpr NetworkProtocol::ConnectionDuration RETRANSMIT_INTERVAL{
        std::chrono::milliseconds{ 100 } };

    /**
     * @brief 下位Transportの所有権を受け取ってReliableTransportを生成します。
     * @details 実際の送受信を担当する下位Transportの所有権を受け取って保存します。
     * @param[in] _inner 下位層として使用するTransportです。
     */
    explicit ReliableTransport(std::unique_ptr<INetworkTransport> _inner);

    /**
     * @brief 指定方式でパケットを送信します。
     * @details Unreliableは下位層へそのまま渡します。Reliableはバックログへ積んでから送るため、
     *          送信失敗やロス後もackを受けるまで再送対象になります。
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
     * @brief 経過時間に応じてReliableバックログを再送します。
     * @details 未ackの相手だけを一定間隔で送ります。ackを受信すると対象がバックログから消えるため、
     *          個別の再送完了フラグは不要です。
     * @param[in] _elapsedTime 前回呼び出しからの経過時間です。
     */
    void Update(NetworkProtocol::ConnectionDuration _elapsedTime) override;

    /**
     * @brief Transport内部イベントを1件取り出します。
     * @details 自身の障害イベントを優先して取り出し、空なら下位Transportのイベントを取得します。
     * @param[out] _outEvent 取り出したイベントの出力先です。
     * @return イベントを取り出せた場合はtrueを返します。
     */
    bool PollEvent(NetworkTransportEvent& _outEvent) override;

    /**
     * @brief 指定相手の未確認Reliable件数を取得します。
     * @details 相手のチャネルを検索してACK待ち件数を返し、未登録の相手なら0を返します。
     * @param[in] _clientId 件数を取得する相手のClientIdです。
     * @return 未確認件数です。
     */
    std::size_t GetPendingReliableCount(ClientId _clientId) const override;

    /**
     * @brief ackを処理しながら受信パケットを上位へ渡します。
     * @details すべての受信ヘッダーのackを先に処理するため、通常パケットへ同梱されたackでも
     *          送信バックログを解放できます。Reliable本体だけは通番順に展開してコールバックします。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     */
    void PollReceive(const ReceiveCallback& _callback) override;

    /**
     * @brief ClientIdと通信先エンドポイントを登録します。
     * @details 下位層で登録に成功した相手のチャネルを用意し、再送タイマーと障害フラグを初期化します。
     * @param[in] _clientId 登録するクライアントIDです。
     * @param[in] _endpoint 登録する通信先エンドポイントです。
     * @return 登録に成功した場合はtrueを返します。
     */
    bool RegisterEndpoint(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    // 同じClientIdへ別のIP候補を足しても、既存Channelの通番や送信履歴は継続して使います。
    // 下位層へ候補を追加し、チャネルを保持したまま再送タイマーと障害フラグを初期化します。
    bool AddEndpointCandidate(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    /**
     * @brief ClientIdのエンドポイントとReliableChannelを破棄します。
     * @details 未ackデータ、受信通番、保留イベントも同時に捨てます。同じClientIdを再登録した際に
     *          以前の接続のackや障害通知を引き継がないためです。
     * @param[in] _clientId 破棄するクライアントIDです。
     * @return 解除に成功した場合はtrueを返します。
     */
    bool UnregisterEndpoint(ClientId _clientId) override;

    /**
     * @brief 下位Transportへの参照を取得します。
     * @details 所有中の下位Transportを参照で返します。呼び出し時は下位Transportの存在が前提です。
     * @return 下位Transportへの参照です。
     */
    INetworkTransport& GetInner();

    /**
     * @brief 現在保持している相手ごとのチャネル数を取得します。
     * @details 相手ごとに保持しているチャネル管理表の件数を返します。
     * @return チャネル数です。
     */
    std::size_t GetChannelCount() const;

private:
    /**
     * @brief 1相手分のReliable送信状態です。
     */
    struct PeerState
    {
        ReliableChannel m_channel;
        // 最後の送信からの経過時間。未ackデータがある間だけUpdateで加算します。
        NetworkProtocol::ConnectionDuration m_elapsedSinceFlush =
            NetworkProtocol::ConnectionDuration::zero();
        // バックログ上限超過後は追加送信・再送を止め、上位へ障害イベントを一度だけ通知します。
        bool m_isFailed = false;
    };

    /**
     * @brief 指定相手の未ackバックログを直ちに送信します。
     * @details 下位層へはUnreliableとして渡します。到達保証はUDP等の下位層ではなく、保持済みの
     *          バックログと累積ackによる再送でこの層が提供します。
     * @param[in] _destination 送信先ClientIdです。
     */
    void FlushChannel(ClientId _destination);

private:
    std::unique_ptr<INetworkTransport> m_inner;
    std::unordered_map<ClientId, PeerState> m_peers;
    std::queue<NetworkTransportEvent> m_events;
};
