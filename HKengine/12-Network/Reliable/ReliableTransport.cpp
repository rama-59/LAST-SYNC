// 【UDPに再送と順序管理を加える層】
// m_innerは実際の送受信を行う下位Transport、m_peersは相手ごとのReliableChannelとタイマーです。
// 受領確認と通番はClientIdに属します。同じ相手へのIPv4/IPv6候補は下位層で管理します。
// 送信: Send → 履歴へ追加 → FlushChannelで送信。ACKが来なければUpdateで同じ履歴を再送します。
// 受信: 下位Transport → ACKで送信履歴を整理 → 束を分解 → 連続した通番の本文だけをコールバックへ。
// Unreliableはこの層で履歴に保存しません。相手へのACKは通常パケットにも同梱できます。
// Reliableでも通信断やプロセス終了を越えた到着は保証できず、履歴上限超過はイベントで上位へ知らせます。

#include "ReliableTransport.h"

#include <utility>
#include <vector>

#include "12-Network/Serializer/ReliableBundleSerializer.h"

// 再送管理を行うTransportを初期化する関数
// 実際の送受信を担当する下位Transportの所有権を受け取って保存します。
ReliableTransport::ReliableTransport(std::unique_ptr<INetworkTransport> _inner)
    : m_inner(std::move(_inner))
{
}

/**
 * @brief Reliableはチャネルへ積み、Unreliableはackだけを付けて素通しします。
 * @details Reliableの場合は相手別の履歴へ通番付きで保存して送信し、履歴超過時は送信を止めてイベントを積みます。
 * @param[in] _destination 送信先クライアントIDです。
 * @param[in] _packetType パケットの種類です。
 * @param[in] _mode 配送方式です。
 * @param[in] _payload 送信するペイロードです。
 */
void ReliableTransport::Send(
    ClientId _destination,
    PACKET_TYPE _packetType,
    DELIVERY_MODE _mode,
    std::span<const std::uint8_t> _payload)
{
    if (!m_inner || !IsValidClientId(_destination))
    {
        return;
    }

    // 相手ごとに独立した通番を持たせます。別の相手からのACKで、この相手の履歴が消えることを防ぎます。
    PeerState& peer = m_peers.try_emplace(_destination).first->second;
    if (peer.m_isFailed)
    {
        return;
    }

    if (_mode == DELIVERY_MODE::UNRELIABLE)
    {
        // Unreliableにも現在の累積ackを同梱し、専用ackパケットを待たずに送信側を進められるようにします。
        m_inner->SendWithAck(
            _destination,
            _packetType,
            _mode,
            _payload,
            peer.m_channel.GetAckToSend());
        return;
    }

    // 通番を付けて送信履歴へコピーしてから送信します。送信後もACKが届くまで履歴を保持します。
    peer.m_channel.Enqueue(_packetType, _payload);
    if (peer.m_channel.IsOverflowed())
    {
        // 上限超過後はこの相手を障害状態にし、Sendと定期再送を停止します。上位層はイベントから切断を判断します。
        peer.m_isFailed = true;
        m_events.push(NetworkTransportEvent{
            NETWORK_TRANSPORT_EVENT_TYPE::RELIABLE_BACKLOG_OVERFLOW,
            _destination });
        return;
    }

    FlushChannel(_destination);
}

/**
 * @brief 再送間隔へ到達したチャネルを再送します。
 * @details 未確認履歴がある相手のタイマーを進め、間隔到達時に再送した後、下位Transportも更新します。
 * @param[in] _elapsedTime 前回呼び出しからの経過時間です。
 */
void ReliableTransport::Update(NetworkProtocol::ConnectionDuration _elapsedTime)
{
    if (_elapsedTime > NetworkProtocol::ConnectionDuration::zero())
    {
        for (auto& [clientId, peer] : m_peers)
        {
            if (peer.m_isFailed || peer.m_channel.GetBacklogSize() == 0)
            {
                continue;
            }

            // 再送単位は個々のエントリではなく、未ackバックログ全体の先頭からのまとまりです。
            peer.m_elapsedSinceFlush += _elapsedTime;
            if (peer.m_elapsedSinceFlush < RETRANSMIT_INTERVAL)
            {
                continue;
            }

            FlushChannel(clientId);
        }
    }
    if (m_inner)
    {
        m_inner->Update(_elapsedTime);
    }
}

/**
 * @brief Transport内部イベントを1件取り出します。
 * @details 自身の障害イベントを優先して取り出し、空なら下位Transportのイベントを取得します。
 * @param[out] _outEvent 取り出したイベントの出力先です。
 * @return イベントを取り出せた場合はtrueを返します。
 */
bool ReliableTransport::PollEvent(NetworkTransportEvent& _outEvent)
{
    if (!m_events.empty())
    {
        _outEvent = m_events.front();
        m_events.pop();
        return true;
    }
    if (m_inner == nullptr)
    {
        return false;
    }
    return m_inner->PollEvent(_outEvent);
}

/**
 * @brief 指定相手の未確認Reliable件数を取得します。
 * @details 相手のチャネルを検索してACK待ち件数を返し、未登録の相手なら0を返します。
 * @param[in] _clientId 件数を取得する相手のClientIdです。
 * @return 未確認件数です。
 */
std::size_t ReliableTransport::GetPendingReliableCount(ClientId _clientId) const
{
    const auto peerIt = m_peers.find(_clientId);
    if (peerIt == m_peers.end())
    {
        return 0;
    }
    return peerIt->second.m_channel.GetBacklogSize();
}

/**
 * @brief 下位Transportからackを取り出しReliableメッセージを展開します。
 * @details ACKで送信履歴を整理し、Reliableの本文を連続通番順に取り出して受信確認と上位通知を行います。
 * @param[in] _callback 各受信パケットに対して実行する関数です。
 */
void ReliableTransport::PollReceive(const ReceiveCallback& _callback)
{
    if (!m_inner || !_callback)
    {
        return;
    }

    m_inner->PollReceiveWithAck(
        [this, &_callback](
            ClientId _source,
            const NetworkEndpoint& _remoteEndpoint,
            PACKET_TYPE _packetType,
            std::span<const std::uint8_t> _payload,
            std::uint16_t _reliableAck)
        {
            auto peerIt = m_peers.find(_source);
            if (peerIt == m_peers.end())
            {
                // Reliable制御には接続ごとの通番状態が必要です。未登録相手の制御パケットは受け入れません。
                if (_packetType == PACKET_TYPE::RELIABLE
                    || _packetType == PACKET_TYPE::RELIABLE_ACK)
                {
                    return;
                }
                _callback(_source, _remoteEndpoint, _packetType, _payload);
                return;
            }

            ReliableChannel& channel = peerIt->second.m_channel;
            // ackは通常パケットにも同梱されるため、種類に関係なく先に送信バックログへ反映します。
            channel.OnAckReceived(_reliableAck);
            if (_packetType == PACKET_TYPE::RELIABLE_ACK)
            {
                // ReliableAckは確認だけを運ぶ制御パケットであり、上位の受信通知は発生させません。
                return;
            }
            if (_packetType != PACKET_TYPE::RELIABLE)
            {
                _callback(_source, _remoteEndpoint, _packetType, _payload);
                return;
            }

            ReliableBundle bundle;
            if (!ReliableBundleSerializer::Read(_payload, bundle))
            {
                // 壊れたReliableデータは順序状態を進めず、送信側が再送するのを待ちます。
                return;
            }

            std::vector<ReliableBundleEntry> deliveredEntries;
            // 受信した全件をそのまま通知せず、重複や欠番より先の番号をここで除外します。
            channel.OnBundleReceived(bundle, deliveredEntries);

            // Runtimeが切断処理でEndpointを解除する前に、受信確認を返します。
            // コールバックがEndpointを解除しても、送信側の再送を先に止められます。
            // 同じ束の再送で新しく渡す本文が0件でもACKを返します。前回のACKだけが失われた場合に再送を止めるためです。
            const std::vector<std::uint8_t> emptyPayload;
            m_inner->SendWithAck(
                _source,
                PACKET_TYPE::RELIABLE_ACK,
                DELIVERY_MODE::UNRELIABLE,
                emptyPayload,
                channel.GetAckToSend());

            for (const ReliableBundleEntry& entry : deliveredEntries)
            {
                _callback(
                    _source,
                    _remoteEndpoint,
                    entry.m_packetType,
                    entry.m_payload);
            }
        });
}

/**
 * @brief 下位Transportへエンドポイントを登録し、チャネルを生成します。
 * @details 下位層で登録に成功した相手のチャネルを用意し、再送タイマーと障害フラグを初期化します。
 * @param[in] _clientId 登録するクライアントIDです。
 * @param[in] _endpoint 登録する通信先エンドポイントです。
 * @return 登録に成功した場合はtrueを返します。
 */
bool ReliableTransport::RegisterEndpoint(
    ClientId _clientId,
    const NetworkEndpoint& _endpoint)
{
    if (!m_inner)
    {
        return false;
    }
    if (!m_inner->RegisterEndpoint(_clientId, _endpoint))
    {
        return false;
    }

    // 既存の通番・送信履歴を維持し、タイマーと障害状態だけを再初期化します。
    PeerState& peer = m_peers.try_emplace(_clientId).first->second;
    peer.m_elapsedSinceFlush = NetworkProtocol::ConnectionDuration::zero();
    peer.m_isFailed = false;
    return true;
}

// 同じClientIdへ別のIP候補を足しても、既存Channelの通番や送信履歴は継続して使います。
// 下位層へ候補を追加し、チャネルを保持したまま再送タイマーと障害フラグを初期化します。
bool ReliableTransport::AddEndpointCandidate(
    ClientId _clientId,
    const NetworkEndpoint& _endpoint)
{
    if (!m_inner)
    {
        return false;
    }
    if (!m_inner->AddEndpointCandidate(_clientId, _endpoint))
    {
        return false;
    }
    // 既存の通番・送信履歴を維持し、タイマーと障害状態だけを再初期化します。
    PeerState& peer = m_peers.try_emplace(_clientId).first->second;
    peer.m_elapsedSinceFlush = NetworkProtocol::ConnectionDuration::zero();
    peer.m_isFailed = false;
    return true;
}

/**
 * @brief 下位Transportのエンドポイントと相手チャネルを破棄します。
 * @details 下位層の登録・相手のチャネル・その相手に関する待機イベントをまとめて取り除きます。
 * @param[in] _clientId 破棄するクライアントIDです。
 * @return 解除に成功した場合はtrueを返します。
 */
bool ReliableTransport::UnregisterEndpoint(ClientId _clientId)
{
    if (!m_inner)
    {
        return false;
    }

    const bool unregistered = m_inner->UnregisterEndpoint(_clientId);

    // チャネルを消すと通番の継続性は失われます。接続をまたぐ再送や古い障害イベントを残しません。
    m_peers.erase(_clientId);
    std::queue<NetworkTransportEvent> remainingEvents;
    while (!m_events.empty())
    {
        const NetworkTransportEvent event = m_events.front();
        m_events.pop();
        if (event.m_clientIdValue != _clientId)
        {
            remainingEvents.push(event);
        }
    }
    m_events = std::move(remainingEvents);
    return unregistered;
}

/**
 * @brief 下位Transportへの参照を返します。
 * @details 所有中の下位Transportを参照で返します。呼び出し時は下位Transportの存在が前提です。
 * @return 下位Transportへの参照です。
 */
INetworkTransport& ReliableTransport::GetInner()
{
    return *m_inner;
}

/**
 * @brief 保持中の相手チャネル数を返します。
 * @details 相手ごとに保持しているチャネル管理表の件数を返します。
 * @return チャネル数です。
 */
std::size_t ReliableTransport::GetChannelCount() const
{
    return m_peers.size();
}

/**
 * @brief 未ackバックログの先頭から1まとまりを下位Transportへ送信します。
 * @details 未確認履歴を1パケット分にまとめ、累積ACK付きで下位層へ送り、再送タイマーを戻します。
 * @param[in] _destination 送信先ClientIdです。
 */
void ReliableTransport::FlushChannel(ClientId _destination)
{
    auto peerIt = m_peers.find(_destination);
    if (peerIt == m_peers.end() || peerIt->second.m_isFailed || !m_inner)
    {
        return;
    }

    const std::vector<std::uint8_t> payload = peerIt->second.m_channel.BuildPayload();
    if (payload.empty())
    {
        return;
    }

    // ReliableBundle自体は下位層の再送機能を使わず、ackを同梱した通常送信として運びます。
    m_inner->SendWithAck(
        _destination,
        PACKET_TYPE::RELIABLE,
        DELIVERY_MODE::UNRELIABLE,
        payload,
        peerIt->second.m_channel.GetAckToSend());
    // 次の再送までの待ち時間をここから数え直し、同じ履歴を毎フレーム送ることを防ぎます。
    peerIt->second.m_elapsedSinceFlush = NetworkProtocol::ConnectionDuration::zero();
}
