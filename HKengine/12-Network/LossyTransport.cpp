// 【通信不良を再現するための層】
// m_innerの前に置き、送信の一部を捨てる・配送を遅らせる・同じ送信を複製する動作を加えます。
// ロス率0.1は各送信で約10%の確率で破棄する設定で、10回に必ず1回捨てる意味ではありません。
// 遅延はパケットごとの配送予定時刻として保存し、Send・Update・PollReceiveの呼び出し時に期限を確認します。
// 受信遅延中は本文をコピーして保持します。待ち時間の間、下位Transportの受信バッファを借り続けません。

#include "LossyTransport.h"

#include <algorithm>
#include <utility>

// 下位Transportの所有権を受け取って初期化する関数
// 受け取ったunique_ptrをメンバーへ移し、通信障害を加える対象として保持します。
LossyTransport::LossyTransport(std::unique_ptr<INetworkTransport> _inner)
    : m_inner(std::move(_inner))
{
}

// 現在の送信条件に従ってパケットを送信または遅延キューへ追加する関数
// ACK値を0としてSendWithAckへ渡し、ロス・遅延・複製の設定を適用します。
void LossyTransport::Send(
    ClientId _destination,
    PACKET_TYPE _packetType,
    DELIVERY_MODE _mode,
    std::span<const std::uint8_t> _payload)
{
    SendWithAck(_destination, _packetType, _mode, _payload, 0);
}

// ReliableAckを保持したまま現在の送信条件を適用する関数
// 期限済みの送信を処理した後にロスを判定し、通過したパケットへ遅延と複製予約を適用します。
void LossyTransport::SendWithAck(
    ClientId _destination,
    PACKET_TYPE _packetType,
    DELIVERY_MODE _mode,
    std::span<const std::uint8_t> _payload,
    std::uint16_t _reliableAck)
{
    FlushDelayedPackets();
    ++m_sendAttemptCount;

    // ロス判定は送信方向だけに適用します。再送パケットもここを通るため、同じ確率で失われます。
    if (ShouldDrop())
    {
        ++m_droppedCount;
        return;
    }

    SendOrDelay(_destination, _packetType, _mode, _payload, _reliableAck);

    // 破棄された送信ではここまで来ないため、複製予約は次にロス判定を通過した送信まで残ります。
    if (m_duplicateNextSend)
    {
        m_duplicateNextSend = false;
        SendOrDelay(_destination, _packetType, _mode, _payload, _reliableAck);
    }
}

// 下位TransportへクライアントIDとエンドポイントを登録する関数
// 指定されたClientIdとEndpointをそのまま下位Transportへ渡し、登録結果を返します。
bool LossyTransport::RegisterEndpoint(ClientId _clientId, const NetworkEndpoint& _endpoint)
{
    return m_inner->RegisterEndpoint(_clientId, _endpoint);
}

// 下位Transportへ通信先候補を追加する関数
// 下位Transportがあれば追加を委譲し、存在しなければfalseを返します。
bool LossyTransport::AddEndpointCandidate(ClientId _clientId, const NetworkEndpoint& _endpoint)
{
    if (m_inner == nullptr)
    {
        return false;
    }
    return m_inner->AddEndpointCandidate(_clientId, _endpoint);
}

// 遅延送信と下位Transportの時間処理を進める関数
// 実時刻で期限済みパケットを送信し、経過時間を下位TransportのUpdateへ渡します。
void LossyTransport::Update(NetworkProtocol::ConnectionDuration _elapsedTime)
{
    FlushDelayedPackets();
    if (m_inner != nullptr)
    {
        m_inner->Update(_elapsedTime);
    }
}

// 下位TransportからクライアントIDのエンドポイント登録を解除する関数
// 指定IDを下位Transportの解除処理へ渡し、その結果を返します。
bool LossyTransport::UnregisterEndpoint(ClientId _clientId)
{
    return m_inner->UnregisterEndpoint(_clientId);
}

// 期限へ到達した受信パケットを処理し、新しい受信パケットを取り込む関数
// ACK付き受信処理を呼び、通知時にACK引数だけを省いて呼び出し元へ渡します。
void LossyTransport::PollReceive(const ReceiveCallback& _callback)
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

// ReliableAckを保持したまま期限到達した受信パケットを処理する関数
// 期限済みの送受信を処理し、新着パケットは受信遅延設定に応じて通知または保存します。
void LossyTransport::PollReceiveWithAck(const ReceiveCallbackWithAck& _callback)
{
    FlushDelayedPackets();
    if (!_callback)
    {
        m_inner->PollReceiveWithAck({});
        return;
    }

    // 先に通知期限を迎えた受信を渡し、新着パケットには現在の遅延設定を適用します。
    FlushDelayedReceivePackets(_callback);
    m_inner->PollReceiveWithAck(
        [this, &_callback](
            ClientId _source,
            const NetworkEndpoint& _remoteEndpoint,
            PACKET_TYPE _packetType,
            std::span<const std::uint8_t> _payload,
            std::uint16_t _reliableAck)
        {
            ReceiveOrDelay(
                _source,
                _remoteEndpoint,
                _packetType,
                _payload,
                _reliableAck,
                _callback);
        });
}

/**
 * @brief 下位Transportの内部イベントを1件取り出します。
 * @details 下位Transportに取り出しを委譲し、下位Transportがなければfalseを返します。
 * @param[out] _outEvent 取り出したイベントの出力先です。
 * @return イベントを取り出せた場合はtrueを返します。
 */
bool LossyTransport::PollEvent(NetworkTransportEvent& _outEvent)
{
    if (m_inner == nullptr)
    {
        return false;
    }
    return m_inner->PollEvent(_outEvent);
}

/**
 * @brief 下位Transportの未確認Reliable件数を取得します。
 * @details 下位Transportへ相手IDを渡して件数を取得し、下位Transportがなければ0を返します。
 * @param[in] _clientId 件数を取得する相手のClientIdです。
 * @return 未確認件数です。
 */
std::size_t LossyTransport::GetPendingReliableCount(ClientId _clientId) const
{
    if (m_inner == nullptr)
    {
        return 0;
    }
    return m_inner->GetPendingReliableCount(_clientId);
}

// 送信パケットを破棄する確率を設定する関数
// 指定値を0～1の範囲に制限し、各送信の破棄判定に使う確率として保存します。
void LossyTransport::SetDropRate(float _dropRate)
{
    m_dropRate = std::clamp(_dropRate, 0.0f, 1.0f);
}

// 現在の送信ロス率を取得する関数
// 現在保存されている送信破棄確率を0～1の値で返します。
float LossyTransport::GetDropRate() const
{
    return m_dropRate;
}

// ロス判定の乱数列を初期化する関数
// 乱数エンジンへseedを設定し、同じ呼び出し順のロス判定を再現できるようにします。
void LossyTransport::SetRandomSeed(std::uint32_t _seed)
{
    m_randomEngine.seed(_seed);
}

// 送信方向へ加える固定遅延を設定する関数
// 負の値を0へ丸めて保存し、以降に送るパケットの配送予定時刻へ反映します。
void LossyTransport::SetSendDelay(std::chrono::milliseconds _delayMilliseconds)
{
    m_sendDelay = std::max(_delayMilliseconds, std::chrono::milliseconds{ 0 });
}

// 現在の固定送信遅延を取得する関数
// 通常の送信遅延設定を返します。一時的なバースト遅延は含みません。
std::chrono::milliseconds LossyTransport::GetSendDelay() const
{
    return m_sendDelay;
}

// 受信方向へ加える固定遅延を設定する関数
// 負の値を0へ丸めて保存し、以降に受信するパケットの通知予定時刻へ反映します。
void LossyTransport::SetReceiveDelay(std::chrono::milliseconds _delayMilliseconds)
{
    m_receiveDelay = std::max(_delayMilliseconds, std::chrono::milliseconds{ 0 });
}

// 現在の固定受信遅延を取得する関数
// 通常の受信遅延設定を返します。一時的なバースト遅延は含みません。
std::chrono::milliseconds LossyTransport::GetReceiveDelay() const
{
    return m_receiveDelay;
}

// 往復相当の合計遅延を送信方向と受信方向へ半分ずつ設定する関数
// 負の値を0へ丸め、整数ミリ秒で2分割した値を送信・受信の両設定へ渡します。
void LossyTransport::SetRoundTripDelay(std::chrono::milliseconds _delayMilliseconds)
{
    const auto clampedDelay = std::max(_delayMilliseconds, std::chrono::milliseconds{ 0 });
    const auto oneWayDelay = clampedDelay / 2;
    SetSendDelay(oneWayDelay);
    SetReceiveDelay(oneWayDelay);
}

// 現在の送信遅延と受信遅延の合計を取得する関数
// 通常設定の送信遅延と受信遅延を加算して返します。
std::chrono::milliseconds LossyTransport::GetRoundTripDelay() const
{
    return m_sendDelay + m_receiveDelay;
}

// 指定時間だけ送信遅延を注入する関数
// 遅延量と継続時間を非負に制限し、送信側だけの一時遅延と終了時刻を設定します。
void LossyTransport::TriggerSendDelayBurst(
    std::chrono::milliseconds _delayMilliseconds,
    std::chrono::milliseconds _durationMilliseconds)
{
    const auto clampedDelay = std::max(_delayMilliseconds, std::chrono::milliseconds{ 0 });
    const auto clampedDuration = std::max(
        _durationMilliseconds,
        std::chrono::milliseconds{ 0 });
    // 送信側だけに一時遅延を設定し、実時刻の終了期限まで有効にします。
    m_burstSendDelay = clampedDelay;
    m_burstReceiveDelay = std::chrono::milliseconds{ 0 };
    m_burstEndTime = std::chrono::steady_clock::now() + clampedDuration;
    m_isBurstDelayActive = clampedDelay.count() > 0 && clampedDuration.count() > 0;
}

// 往復相当のバースト遅延を送信方向と受信方向へ半分ずつ注入する関数
// 往復分を送受信へ2分割し、実時刻に基づく終了期限まで一時遅延を有効にします。
void LossyTransport::TriggerRoundTripDelayBurst(
    std::chrono::milliseconds _delayMilliseconds,
    std::chrono::milliseconds _durationMilliseconds)
{
    const auto clampedDelay = std::max(_delayMilliseconds, std::chrono::milliseconds{ 0 });
    const auto clampedDuration = std::max(
        _durationMilliseconds,
        std::chrono::milliseconds{ 0 });
    const auto oneWayDelay = clampedDelay / 2;
    // 往復分を送受信へ半分ずつ割り当て、どちらも同じ終了期限で元の遅延設定へ戻します。
    m_burstSendDelay = oneWayDelay;
    m_burstReceiveDelay = oneWayDelay;
    m_burstEndTime = std::chrono::steady_clock::now() + clampedDuration;
    m_isBurstDelayActive = oneWayDelay.count() > 0 && clampedDuration.count() > 0;
}

// 遅延キューで送信待ちになっているパケット数を取得する関数
// 配送予定時刻を待っている送信キューの件数を返します。
std::size_t LossyTransport::GetDelayedPacketCount() const
{
    return m_delayedPackets.size();
}

// 遅延キューで受信待ちになっているパケット数を取得する関数
// 通知予定時刻を待っている受信キューの件数を返します。
std::size_t LossyTransport::GetDelayedReceivePacketCount() const
{
    return m_delayedReceivePackets.size();
}

// 次に成功する送信を同一内容でもう1回送るよう予約する関数
// 複製フラグを立て、次にロス判定を通過した送信で同じデータをもう1回処理します。
void LossyTransport::TriggerDuplicateNextSend()
{
    m_duplicateNextSend = true;
}

// Sendが呼ばれた回数を取得する関数
// ロス判定前に加算した送信要求数を返します。複製分は別要求として数えません。
std::size_t LossyTransport::GetSendAttemptCount() const
{
    return m_sendAttemptCount;
}

// ロスとして送信しなかった回数を取得する関数
// 送信時のロス判定で破棄した回数を返します。実回線での欠損数ではありません。
std::size_t LossyTransport::GetDroppedCount() const
{
    return m_droppedCount;
}

// 送信期限へ到達したパケットを下位Transportへ渡す関数
// 送信キュー全体の期限を確認し、到達したパケットをACK付きで送ってキューから除きます。
void LossyTransport::FlushDelayedPackets()
{
    const auto currentTime = std::chrono::steady_clock::now();
    // 遅延はUpdateの経過時間ではなく実時間で判定し、Send/PollReceiveを呼んだ際に配送します。
    // 遅延設定の変更で期限の順序が入れ替わるため、先頭で止めず全件を確認します。
    auto packetIt = m_delayedPackets.begin();
    while (packetIt != m_delayedPackets.end())
    {
        if (packetIt->m_sendTime > currentTime)
        {
            ++packetIt;
            continue;
        }

        m_inner->SendWithAck(
            packetIt->m_destination,
            packetIt->m_type,
            packetIt->m_mode,
            packetIt->m_payload,
            packetIt->m_reliableAck);
        packetIt = m_delayedPackets.erase(packetIt);
    }
}

// 受信期限へ到達したパケットを呼び出し元へ渡す関数
// 受信キュー全体の期限を確認し、到達したパケットを通知してキューから除きます。
void LossyTransport::FlushDelayedReceivePackets(const ReceiveCallbackWithAck& _callback)
{
    const auto currentTime = std::chrono::steady_clock::now();
    // 期限は受信順と一致するとは限らないため、キュー全体から通知可能なパケットを探します。
    auto packetIt = m_delayedReceivePackets.begin();
    while (packetIt != m_delayedReceivePackets.end())
    {
        if (packetIt->m_receiveTime > currentTime)
        {
            ++packetIt;
            continue;
        }

        _callback(
            packetIt->m_source,
            packetIt->m_remoteEndpoint,
            packetIt->m_type,
            packetIt->m_payload,
            packetIt->m_reliableAck);
        packetIt = m_delayedReceivePackets.erase(packetIt);
    }
}

// パケットを現在の送信遅延設定に従って送信またはキューへ追加する関数
// 通常遅延と有効な一時遅延の大きい方を使い、遅延0なら即送信、それ以外は本文を保存します。
void LossyTransport::SendOrDelay(
    ClientId _destination,
    PACKET_TYPE _packetType,
    DELIVERY_MODE _mode,
    std::span<const std::uint8_t> _payload,
    std::uint16_t _reliableAck)
{
    const auto currentTime = std::chrono::steady_clock::now();
    UpdateBurstDelay(currentTime);
    // 一時遅延の期限を更新し、通常遅延と有効な一時遅延の大きい方を今回の配送に使います。
    auto effectiveDelay = m_sendDelay;
    if (m_isBurstDelayActive)
    {
        effectiveDelay = (std::max)(m_sendDelay, m_burstSendDelay);
    }
    if (effectiveDelay.count() == 0)
    {
        m_inner->SendWithAck(
            _destination,
            _packetType,
            _mode,
            _payload,
            _reliableAck);
        return;
    }

    // 遅延はここで決めた配送予定時刻へ固定します。後から設定を変えても、このパケットの予定時刻は変わりません。
    m_delayedPackets.push_back(
        DelayedPacket{
            _destination,
            _packetType,
            _mode,
            _reliableAck,
            std::vector<std::uint8_t>(_payload.begin(), _payload.end()),
            currentTime + effectiveDelay });
}

// パケットを現在の受信遅延設定に従って処理またはキューへ追加する関数
// 有効な受信遅延が0なら即通知し、それ以外は本文・Endpoint・ACKを期限付きで保存します。
void LossyTransport::ReceiveOrDelay(
    ClientId _source,
    const NetworkEndpoint& _remoteEndpoint,
    PACKET_TYPE _packetType,
    std::span<const std::uint8_t> _payload,
    std::uint16_t _reliableAck,
    const ReceiveCallbackWithAck& _callback)
{
    const auto currentTime = std::chrono::steady_clock::now();
    UpdateBurstDelay(currentTime);
    // 一時遅延の期限を更新し、通常遅延と有効な一時遅延の大きい方を今回の配送に使います。
    auto effectiveDelay = m_receiveDelay;
    if (m_isBurstDelayActive)
    {
        effectiveDelay = (std::max)(m_receiveDelay, m_burstReceiveDelay);
    }
    if (effectiveDelay.count() == 0)
    {
        _callback(_source, _remoteEndpoint, _packetType, _payload, _reliableAck);
        return;
    }

    // 下位Transportの受信バッファは使い回されるため、遅延中に必要な本文とACKを保存します。
    m_delayedReceivePackets.push_back(
        DelayedReceivePacket{
            _source,
            _remoteEndpoint,
            _packetType,
            _reliableAck,
            std::vector<std::uint8_t>(_payload.begin(), _payload.end()),
            currentTime + effectiveDelay });
}

/**
 * @brief バースト遅延の期限切れ状態を更新します。
 * @details 実時刻が終了期限に達した場合だけ、一時遅延の有効フラグと送受信遅延量を消去します。
 * @param[in] _currentTime 判定に使用する現在時刻です。
 */
void LossyTransport::UpdateBurstDelay(std::chrono::steady_clock::time_point _currentTime)
{
    if (!m_isBurstDelayActive || _currentTime < m_burstEndTime)
    {
        return;
    }

    m_isBurstDelayActive = false;
    m_burstSendDelay = std::chrono::milliseconds{ 0 };
    m_burstReceiveDelay = std::chrono::milliseconds{ 0 };
}

// 現在のロス率に従って送信を破棄するか判定する関数
// ロス率0以下なら通過させ、それ以外は乱数が設定確率を下回るかで判定します。
bool LossyTransport::ShouldDrop()
{
    if (m_dropRate <= 0.0f)
    {
        return false;
    }

    // 乱数値が設定確率より小さいときに破棄します。同じseedと呼び出し順で結果を再現できます。
    return m_distribution(m_randomEngine) < m_dropRate;
}
