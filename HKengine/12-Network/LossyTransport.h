#pragma once

// このファイルは、
// 実際のINetworkTransportをラップし、送信パケットのロス、重複と送受信遅延をその場で
// 注入できるデコレータを定義しています。
// Console_TestのTestSupport::LossyTransportと異なり、本実装(HKClient)に組み込み、
// ImGuiのデバッグ表示から実行中にロス率を操作することを目的とします。
// そのため乱数によるロス判定を行い、決定的な再現性は求めません。

#include <chrono>
#include <cstddef>
#include <memory>
#include <random>
#include <span>
#include <vector>

#include "INetworkTransport.h"

/**
 * @brief 送信ロス・重複と、送受信それぞれの遅延を注入するTransportデコレータです。
 */
class LossyTransport final : public INetworkTransport
{
public:
    /**
     * @brief ラップするINetworkTransportの所有権を受け取ります。
     * @details 受け取ったunique_ptrをメンバーへ移し、通信障害を加える対象として保持します。
     * @param[in] _inner 実際の送受信を行うTransportです。
     */
    explicit LossyTransport(std::unique_ptr<INetworkTransport> _inner);

    /**
     * @brief 指定クライアントへパケットを送信します。
     * @details ACK値を0としてSendWithAckへ渡し、ロス・遅延・複製の設定を適用します。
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
     * @brief ReliableAckを保持して送信ロス・遅延を注入します。
     * @details 期限済みの送信を処理した後にロスを判定し、通過したパケットへ遅延と複製予約を適用します。
     * @param[in] _destination 送信先クライアントIDです。
     * @param[in] _packetType パケットの種類です。
     * @param[in] _mode 配送方式です。
     * @param[in] _payload 送信するペイロードです。
     * @param[in] _reliableAck ヘッダーへ載せるack通番です。
     */
    void SendWithAck(
        ClientId _destination,
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload,
        std::uint16_t _reliableAck) override;

    /**
     * @brief ClientIdと通信先エンドポイントを関連付けます。
     * @details 指定されたClientIdとEndpointをそのまま下位Transportへ渡し、登録結果を返します。
     * @param[in] _clientId 登録するクライアントIDです。
     * @param[in] _endpoint 登録する通信先エンドポイントです。
     * @return 登録に成功した場合はtrueを返します。
     */
    bool RegisterEndpoint(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    // 下位Transportへ通信先候補を追加する関数
    // 下位Transportがあれば追加を委譲し、存在しなければfalseを返します。
    bool AddEndpointCandidate(
        ClientId _clientId,
        const NetworkEndpoint& _endpoint) override;

    // 遅延送信と下位Transportの時間処理を進める関数
    // 実時刻で期限済みパケットを送信し、経過時間を下位TransportのUpdateへ渡します。
    void Update(NetworkProtocol::ConnectionDuration _elapsedTime) override;

    /**
     * @brief ClientIdが所有するエンドポイント対応を解除します。
     * @details 指定IDを下位Transportの解除処理へ渡し、その結果を返します。
     * @param[in] _clientId 登録を解除するクライアントIDです。
     * @return 解除に成功した場合はtrueを返します。
     */
    bool UnregisterEndpoint(ClientId _clientId) override;

    /**
     * @brief 受信済みパケットを遅延設定に従って処理します。
     * @details ACK付き受信処理を呼び、通知時にACK引数だけを省いて呼び出し元へ渡します。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     */
    void PollReceive(const ReceiveCallback& _callback) override;

    /**
     * @brief ReliableAckを保持して受信遅延を処理します。
     * @details 期限済みの送受信を処理し、新着パケットは受信遅延設定に応じて通知または保存します。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     */
    void PollReceiveWithAck(const ReceiveCallbackWithAck& _callback) override;

    /**
     * @brief 下位Transportの内部イベントを1件取り出します。
     * @details 下位Transportに取り出しを委譲し、下位Transportがなければfalseを返します。
     * @param[out] _outEvent 取り出したイベントの出力先です。
     * @return イベントを取り出せた場合はtrueを返します。
     */
    bool PollEvent(NetworkTransportEvent& _outEvent) override;

    /**
     * @brief 下位Transportの未確認Reliable件数を取得します。
     * @details 下位Transportへ相手IDを渡して件数を取得し、下位Transportがなければ0を返します。
     * @param[in] _clientId 件数を取得する相手のClientIdです。
     * @return 未確認件数です。
     */
    std::size_t GetPendingReliableCount(ClientId _clientId) const override;

    /**
     * @brief 送信をロスさせる確率を設定します。
     * @details 指定値を0～1の範囲に制限し、各送信の破棄判定に使う確率として保存します。
     * @param[in] _dropRate 0.0(ロスしない)から1.0(必ずロスする)の範囲です。範囲外は丸めます。
     */
    void SetDropRate(float _dropRate);

    /**
     * @brief 現在のロス確率を取得します。
     * @details 現在保存されている送信破棄確率を0～1の値で返します。
     */
    float GetDropRate() const;

    /**
     * @brief ロス判定用の乱数列をテスト用シードへ固定します。
     * @details 乱数エンジンへseedを設定し、同じ呼び出し順のロス判定を再現できるようにします。
     * @param[in] _seed 乱数エンジンへ設定するシードです。
     */
    void SetRandomSeed(std::uint32_t _seed);

    /**
     * @brief 送信パケットへ加える固定遅延を設定します。
     * @details 負の値を0へ丸めて保存し、以降に送るパケットの配送予定時刻へ反映します。
     * @param[in] _delayMilliseconds 遅延時間です。0未満は0へ丸めます。
     */
    void SetSendDelay(std::chrono::milliseconds _delayMilliseconds);

    /**
     * @brief 現在の固定送信遅延を取得します。
     * @details 通常の送信遅延設定を返します。一時的なバースト遅延は含みません。
     * @return 固定送信遅延を返します。
     */
    std::chrono::milliseconds GetSendDelay() const;

    /**
     * @brief 受信パケットへ加える固定遅延を設定します。
     * @details 負の値を0へ丸めて保存し、以降に受信するパケットの通知予定時刻へ反映します。
     * @param[in] _delayMilliseconds 遅延時間です。0未満は0へ丸めます。
     */
    void SetReceiveDelay(std::chrono::milliseconds _delayMilliseconds);

    /**
     * @brief 現在の固定受信遅延を取得します。
     * @details 通常の受信遅延設定を返します。一時的なバースト遅延は含みません。
     * @return 固定受信遅延を返します。
     */
    std::chrono::milliseconds GetReceiveDelay() const;

    /**
     * @brief 合計遅延を送信と受信へ半分ずつ設定します。
     * @details 負の値を0へ丸め、整数ミリ秒で2分割した値を送信・受信の両設定へ渡します。
     * @param[in] _delayMilliseconds 往復相当の合計遅延です。0未満は0へ丸めます。
     */
    void SetRoundTripDelay(std::chrono::milliseconds _delayMilliseconds);

    /**
     * @brief 現在の送信遅延と受信遅延の合計を取得します。
     * @details 通常設定の送信遅延と受信遅延を加算して返します。
     * @return 往復相当の合計遅延を返します。
     */
    std::chrono::milliseconds GetRoundTripDelay() const;

    /**
     * @brief 指定時間だけ固定送信遅延を一時的に注入します。
     * @details 遅延量と継続時間を非負に制限し、送信側だけの一時遅延と終了時刻を設定します。
     * @param[in] _delayMilliseconds バースト中に加える送信遅延です。
     * @param[in] _durationMilliseconds 遅延を有効にする時間です。
     */
    void TriggerSendDelayBurst(
        std::chrono::milliseconds _delayMilliseconds,
        std::chrono::milliseconds _durationMilliseconds);

    /**
     * @brief 指定時間だけ往復相当の合計遅延を送信と受信へ半分ずつ注入します。
     * @details 往復分を送受信へ2分割し、実時刻に基づく終了期限まで一時遅延を有効にします。
     * @param[in] _delayMilliseconds バースト中の往復相当合計遅延です。
     * @param[in] _durationMilliseconds 遅延を有効にする時間です。
     */
    void TriggerRoundTripDelayBurst(
        std::chrono::milliseconds _delayMilliseconds,
        std::chrono::milliseconds _durationMilliseconds);

    /**
     * @brief 遅延キューで送信待ちになっているパケット数を取得します。
     * @details 配送予定時刻を待っている送信キューの件数を返します。
     * @return 送信待ちパケット数を返します。
     */
    std::size_t GetDelayedPacketCount() const;

    /**
     * @brief 遅延キューで受信待ちになっているパケット数を取得します。
     * @details 通知予定時刻を待っている受信キューの件数を返します。
     * @return 受信待ちパケット数を返します。
     */
    std::size_t GetDelayedReceivePacketCount() const;

    /**
     * @brief 次に成功する1回の送信を、同一内容でもう1回多く送ります(重複配送の再現)。
     * @details 複製フラグを立て、次にロス判定を通過した送信で同じデータをもう1回処理します。
     */
    void TriggerDuplicateNextSend();

    /**
     * @brief Sendが呼ばれた回数(ロスした送信も含む)を取得します。
     * @details ロス判定前に加算した送信要求数を返します。複製分は別要求として数えません。
     */
    std::size_t GetSendAttemptCount() const;

    /**
     * @brief ロスとして送信しなかった回数を取得します。
     * @details 送信時のロス判定で破棄した回数を返します。実回線での欠損数ではありません。
     */
    std::size_t GetDroppedCount() const;

private:
    /**
     * @brief 送信期限へ到達した遅延パケットを内部Transportへ渡します。
     * @details 送信キュー全体の期限を確認し、到達したパケットをACK付きで送ってキューから除きます。
     */
    void FlushDelayedPackets();

    /**
     * @brief 受信期限へ到達した遅延パケットを呼び出し元へ渡します。
     * @details 受信キュー全体の期限を確認し、到達したパケットを通知してキューから除きます。
     * @param[in] _callback 各受信パケットに対して実行する関数です。
     */
    void FlushDelayedReceivePackets(const ReceiveCallbackWithAck& _callback);

    /**
     * @brief パケットを現在の遅延設定に従って即時送信または遅延キューへ追加します。
     * @details 通常遅延と有効な一時遅延の大きい方を使い、遅延0なら即送信、それ以外は本文を保存します。
     * @param[in] _destination 送信先クライアントIDです。
     * @param[in] _packetType パケットの種類です。
     * @param[in] _mode 配送方式です。
     * @param[in] _payload 送信するペイロードです。
     */
    void SendOrDelay(
        ClientId _destination,
        PACKET_TYPE _packetType,
        DELIVERY_MODE _mode,
        std::span<const std::uint8_t> _payload,
        std::uint16_t _reliableAck);

    /**
     * @brief 下位Transportから受け取ったパケットを即時処理または受信遅延キューへ追加します。
     * @details 有効な受信遅延が0なら即通知し、それ以外は本文・Endpoint・ACKを期限付きで保存します。
     * @param[in] _source 送信元クライアントIDです。
     * @param[in] _remoteEndpoint 送信元エンドポイントです。
     * @param[in] _packetType パケットの種類です。
     * @param[in] _payload 受信したペイロードです。
     * @param[in] _reliableAck 受信したack通番です。
     * @param[in] _callback 即時処理時に実行する関数です。
     */
    void ReceiveOrDelay(
        ClientId _source,
        const NetworkEndpoint& _remoteEndpoint,
        PACKET_TYPE _packetType,
        std::span<const std::uint8_t> _payload,
        std::uint16_t _reliableAck,
        const ReceiveCallbackWithAck& _callback);

    /**
     * @brief バースト遅延の期限切れ状態を更新します。
     * @details 実時刻が終了期限に達した場合だけ、一時遅延の有効フラグと送受信遅延量を消去します。
     * @param[in] _currentTime 判定に使用する現在時刻です。
     */
    void UpdateBurstDelay(std::chrono::steady_clock::time_point _currentTime);

    /**
     * @brief 現在のロス率に従って送信を破棄するか判定します。
     * @details ロス率0以下なら通過させ、それ以外は乱数が設定確率を下回るかで判定します。
     * @return 送信を破棄する場合はtrueを返します。
     */
    bool ShouldDrop();

private:
    /** @brief 遅延キューに保持する送信パケットです。 */
    struct DelayedPacket
    {
        ClientId m_destination = INVALID_CLIENT_ID;
        PACKET_TYPE m_type = PACKET_TYPE::NONE;
        DELIVERY_MODE m_mode = DELIVERY_MODE::UNRELIABLE;
        std::uint16_t m_reliableAck = 0;
        std::vector<std::uint8_t> m_payload;
        std::chrono::steady_clock::time_point m_sendTime;
    };

    /** @brief 遅延キューに保持する受信パケットです。 */
    struct DelayedReceivePacket
    {
        ClientId m_source = INVALID_CLIENT_ID;
        NetworkEndpoint m_remoteEndpoint;
        PACKET_TYPE m_type = PACKET_TYPE::NONE;
        std::uint16_t m_reliableAck = 0;
        std::vector<std::uint8_t> m_payload;
        std::chrono::steady_clock::time_point m_receiveTime;
    };

    std::unique_ptr<INetworkTransport> m_inner;
    float m_dropRate = 0.0f;
    std::chrono::milliseconds m_sendDelay{ 0 };
    std::chrono::milliseconds m_receiveDelay{ 0 };
    std::chrono::milliseconds m_burstSendDelay{ 0 };
    std::chrono::milliseconds m_burstReceiveDelay{ 0 };
    std::chrono::steady_clock::time_point m_burstEndTime{};
    bool m_isBurstDelayActive = false;
    std::vector<DelayedPacket> m_delayedPackets;
    std::vector<DelayedReceivePacket> m_delayedReceivePackets;
    bool m_duplicateNextSend = false;
    std::size_t m_sendAttemptCount = 0;
    std::size_t m_droppedCount = 0;
    std::mt19937 m_randomEngine{ std::random_device{}() };
    std::uniform_real_distribution<float> m_distribution{ 0.0f, 1.0f };
};
