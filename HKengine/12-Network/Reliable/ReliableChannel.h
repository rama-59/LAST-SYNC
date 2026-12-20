#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>

#include "12-Network/Serializer/ReliableBundleSerializer.h"

/**
 * @brief 1相手分のReliableバックログと受信通番を管理する純粋な通信ロジックです。
 * @details このクラスは通番、累積ack、順序保証だけを担当します。実際の送受信と再送時刻の管理は
 *          ReliableTransportが担当するため、チャネル単体はネットワークI/Oや時間に依存しません。
 */
class ReliableChannel
{
public:
    inline static constexpr std::size_t MAX_BACKLOG_SIZE = 32;

    /**
     * @brief ReliableChannelを生成します。
     * @details 指定された開始通番を、次に送信するメッセージの採番値として保存します。
     * @param[in] _firstSendSequence 最初に割り当てる送信通番です。
     */
    explicit ReliableChannel(std::uint16_t _firstSendSequence = 1);

    /**
     * @brief Reliableメッセージをバックログへ追加します。
     * @details ackを受けるまで元のペイロードを保持します。同じバックログを再度エンコードできるため、
     *          パケットロス時も同じ通番で再送できます。
     * @param[in] _packetType 包装するメッセージの種類です。
     * @param[in] _payload 包装するメッセージのペイロードです。
     * @return 割り当てたReliable通番を返します。
     */
    std::uint16_t Enqueue(
        PACKET_TYPE _packetType,
        std::span<const std::uint8_t> _payload);

    /**
     * @brief 未ackメッセージを古い順にエンコードします。
     * @details 先頭から連続した範囲だけを詰めます。サイズ上限で後続を送れない場合も、先行通番を
     *          先に届けて累積ackを進めることで順序保証を維持します。
     * @return サイズ上限までのReliableエントリを含む送信ペイロードです。送信できない場合は空です。
     */
    std::vector<std::uint8_t> BuildPayload() const;

    /**
     * @brief 相手から受信したackまでをバックログから削除します。
     * @details ackは「この通番まで連続して処理済み」を表す累積値です。途中の通番だけを削除しないため、
     *          受信側で欠番がある間は必要な再送データが残ります。
     * @param[in] _ack 相手が最後に処理した通番です。
     */
    void OnAckReceived(std::uint16_t _ack);

    /**
     * @brief Reliableまとまりを受信し、連続して適用できるエントリだけを取り出します。
     * @details 次に必要な通番だけを上位へ渡し、重複通番と欠番の先の通番は適用しません。
     *          再送されたまとまりに欠番が含まれれば、その通番以降を順番に取り出せます。
     * @param[in] _bundle 受信したReliableまとまりです。
     * @param[out] _out 取り出したエントリを追加する出力先です。
     */
    void OnBundleReceived(
        const ReliableBundle& _bundle,
        std::vector<ReliableBundleEntry>& _out);

    /**
     * @brief 送信するackとして最後に処理した通番を取得します。
     * @details 欠番の先を受信していてもackは進めません。送信側はこの値より後を再送し続けます。
     * @return 最後に処理した通番です。まだ処理していない場合は0です。
     */
    std::uint16_t GetAckToSend() const;

    /**
     * @brief 未ackバックログが上限を超えたか確認します。
     * @details ACK待ち履歴の件数を上限と比較し、上限ちょうどではなく超過した場合にtrueを返します。
     * @return 32件を超えている場合はtrueを返します。
     */
    bool IsOverflowed() const;

    /**
     * @brief 未ackバックログの件数を取得します。
     * @details 送信後もACK待ちで残っている履歴の件数を返します。
     * @return 未ackバックログの件数です。
     */
    std::size_t GetBacklogSize() const;

private:
    // 先頭から「相手がまだ連続処理を確認していない」通番だけを保持します。
    std::deque<ReliableBundleEntry> m_backlog;
    std::uint16_t m_nextSendSequence = 1;
    std::uint16_t m_lastReceivedSequence = 0;
    bool m_hasReceivedSequence = false;
};
