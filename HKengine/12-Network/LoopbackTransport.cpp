// 【同じプロセス内で通信を模擬する】
// ソケットを使わず、ConnectPeerで結んだ相手の受信キューへ本文をコピーします。
// Send時に相手の処理を直接呼ばず、相手のPollReceive時に通知する点は通常の送受信と同じです。
// 実ネットワークなしで接続処理やReliable層を動かすためのTransportです。IP・ポートの経路選択は行いません。

#include "LoopbackTransport.h"

#include <utility>

// 同一プロセス内の通信相手を設定します。
// 相手Transportへの非所有ポインターを保存し、以降の送信先に使います。
void LoopbackTransport::ConnectPeer(LoopbackTransport& _peer)
{
    // 相手を所有するポインターではありません。利用中は呼び出し側で相手の寿命を維持する必要があります。
    m_peer = &_peer;
}

// ACKを指定せずにパケットを送る関数
// ACK値を0としてSendWithAckへ渡し、同じ送信条件で処理します。
void LoopbackTransport::Send(
    ClientId _destination,
    PACKET_TYPE _packetType,
    DELIVERY_MODE _mode,
    std::span<const std::uint8_t> _payload)
{
    SendWithAck(_destination, _packetType, _mode, _payload, 0);
}

// ACK付きパケットを相手へ渡す関数
// 宛先IDと接続相手を確認し、本文とACKを相手の受信キューへコピーします。
void LoopbackTransport::SendWithAck(
    ClientId _destination,
    PACKET_TYPE _packetType,
    DELIVERY_MODE _mode,
    std::span<const std::uint8_t> _payload,
    std::uint16_t _reliableAck)
{
    // 無効なClientId宛には送信しません。
    if (!IsValidClientId(_destination))
    {
        return;
    }

    // 接続相手が設定されていない場合は送信できません。
    if (m_peer == nullptr)
    {
        return;
    }

    // 接続相手と送信先IDが一致しない場合は送信しません。
    if (_destination != m_peerClientId)
    {
        return;
    }

    // 接続相手の受信キューへパケット情報を渡します。
    m_peer->EnqueueReceive(
        _packetType,
        _mode,
        _payload,
        _reliableAck);
}

// 接続相手のClientIdを登録する関数
// 相手の存在とIDを検証し、別IDで登録済みなら拒否します。IP情報は使いません。
bool LoopbackTransport::RegisterEndpoint(ClientId _clientId, const NetworkEndpoint& _endpoint)
{
    (void)_endpoint;

    // 接続相手が設定されていない場合は登録できません。
    if (m_peer == nullptr)
    {
        return false;
    }

    // 無効なClientIdは登録できません。
    if (!IsValidClientId(_clientId))
    {
        return false;
    }

    // 同じ接続相手に別のClientIdを上書きすることはできません。
    if (IsValidClientId(m_peerClientId)
        && m_peerClientId != _clientId)
    {
        return false;
    }

    // 接続相手を表すClientIdを登録します。
    m_peerClientId = _clientId;

    return true;
}

// 実経路はConnectPeerで決まる1相手だけなので、IP候補の追加もClientIdの登録へまとめます。
// RegisterEndpointへ委譲し、ConnectPeerで結んだ相手にClientIdを対応付けます。
bool LoopbackTransport::AddEndpointCandidate(ClientId _clientId, const NetworkEndpoint& _endpoint)
{
    return RegisterEndpoint(_clientId, _endpoint);
}

// 接続相手のID登録を解除する関数
// 指定IDが登録中の相手と一致する場合だけ、登録IDを無効値へ戻します。
bool LoopbackTransport::UnregisterEndpoint(ClientId _clientId)
{
    if (m_peerClientId != _clientId)
    {
        return false;
    }

    m_peerClientId = INVALID_CLIENT_ID;
    return true;
}

// ACKを省いた形式で受信を通知する関数
// PollReceiveWithAckに渡すコールバックを包み、本文などの4引数だけを転送します。
void LoopbackTransport::PollReceive(const ReceiveCallback& _callback)
{
	if (!_callback)
	{
		PollReceiveWithAck({});
		return;
	}

	PollReceiveWithAck(
		[&_callback](
			ClientId _source,
			const NetworkEndpoint& _remoteEndpoint,
			PACKET_TYPE _packetType,
			std::span<const std::uint8_t> _payload,
			std::uint16_t)
		{
			_callback(_source, _remoteEndpoint, _packetType, _payload);
		});
}

// 受信キューを順に通知する関数
// キューから1件ずつ取り出して本文とACKを通知します。通知先がなければ保持します。
void LoopbackTransport::PollReceiveWithAck(const ReceiveCallbackWithAck& _callback)
{
	// 通知先がない場合は、受信キューを消費せずに残します。
    if (!_callback)
    {
        return;
    }

	while (!m_receiveQueue.empty())// 受信キューが空になるまで、コールバックを呼び出します。
    {
        // コールバックから新たな送受信が起きても、今渡すパケットをキューと独立して保持します。
        QueuedPacket packet = std::move(m_receiveQueue.front());
        m_receiveQueue.pop();

        // UDPと同様に、受信側が登録済みの対向ClientIdから送信元を解決します。
        _callback(
            m_peerClientId,
            NetworkEndpoint{},
            packet.m_packetType,
            packet.m_payload,
            packet.m_reliableAck);
    }
}

// 未処理の受信件数を取得する関数
// 受信キューに残っているパケット数を返し、キューは消費しません。
std::size_t LoopbackTransport::GetPendingReceiveCount() const
{
    return m_receiveQueue.size();
}

// 受信待ちパケットを保存する関数
// 本文を所有するバッファへコピーし、種類・配送方式・ACKとともにキュー末尾へ積みます。
void LoopbackTransport::EnqueueReceive(
    PACKET_TYPE _packetType,
    DELIVERY_MODE _mode,
    std::span<const std::uint8_t> _payload,
    std::uint16_t _reliableAck)
{
    QueuedPacket packet;
    packet.m_packetType = _packetType;
    packet.m_mode = _mode;
    packet.m_reliableAck = _reliableAck;

    // spanの参照先が後で消えてもよいように、キュー内部へコピーします。
    packet.m_payload.assign(_payload.begin(), _payload.end());

    m_receiveQueue.push(std::move(packet));
}
