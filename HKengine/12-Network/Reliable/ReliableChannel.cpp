// 【通番と累積ACK】
// 通番(sequence)は送信メッセージへ順番に付ける番号、ACKは相手から届く受信確認です。
// 累積ACK=3は「1～3を連続して受理済み」を意味し、送信側は4以降だけを保持します。
// m_backlogはACK待ちの送信履歴で、送っただけでは消しません。同じ番号・本文で再送するためです。
// 受信側は次の番号だけを渡します。1の次に3が届いても、2を待つ間は3を適用しません。
// このクラスは保存と順序判定だけを担当し、実際の送信や再送間隔はReliableTransportが管理します。

#include "ReliableChannel.h"

#include <algorithm>
#include <vector>

#include "12-Network/Reliable/SequenceNumber.h"
#include "12-Network/Serializer/ByteWriter.h"

// 相手ごとのReliable通番管理を初期化する関数
// 指定された開始通番を、次に送信するメッセージの採番値として保存します。
ReliableChannel::ReliableChannel(std::uint16_t _firstSendSequence)
    : m_nextSendSequence(_firstSendSequence)
{
}

/**
 * @brief Reliableメッセージへ通番を割り当ててバックログへ追加します。
 * @details 次の通番を割り当てて採番値を進め、本文をコピーしてACK待ち履歴の末尾へ追加します。
 * @param[in] _packetType 包装するメッセージの種類です。
 * @param[in] _payload 包装するメッセージのペイロードです。
 * @return 割り当てたReliable通番を返します。
 */
std::uint16_t ReliableChannel::Enqueue(
    PACKET_TYPE _packetType,
    std::span<const std::uint8_t> _payload)
{
    const std::uint16_t assignedSequence = m_nextSendSequence;
    // uint16_tのインクリメントで自然に0へ折り返し、比較はIsSequenceNewerが担当します。
    ++m_nextSendSequence;

    // 呼び出し元のpayloadは一時的なspanなので、ACK待ちの間も本文が残るようvectorへコピーします。
    m_backlog.push_back(
        ReliableBundleEntry{
            assignedSequence,
            _packetType,
            std::vector<std::uint8_t>(_payload.begin(), _payload.end()) });
    return assignedSequence;
}

/**
 * @brief 未ackメッセージをサイズ上限まで古い順にエンコードします。
 * @details 未確認履歴を古い順にサイズ上限まで直列化します。作成後もACKが来るまで履歴を保持します。
 * @return 送信対象のReliableペイロードです。送信対象がない場合は空です。
 */
std::vector<std::uint8_t> ReliableChannel::BuildPayload() const
{
    if (m_backlog.empty())
    {
        return {};
    }

    // シリアライズは送信データを作るだけです。成功しても履歴を削除せず、ACK受信時に初めて削除します。
    const std::vector<ReliableBundleEntry> entries(
        m_backlog.begin(),
        m_backlog.end());
    ByteWriter writer;
    if (!ReliableBundleSerializer::Write(
        writer,
        entries))
    {
        return {};
    }

    return writer.GetBuffer();
}

/**
 * @brief 受信ack以前の送信済みメッセージをバックログから削除します。
 * @details 通番の数値順ではなく折り返し対応の比較を使い、65535の次に0をackした場合も
 *          古いバックログを正しく解放します。
 * @param[in] _ack 相手が最後に処理した通番です。
 */
void ReliableChannel::OnAckReceived(std::uint16_t _ack)
{
    // 例: 履歴[5,6,7]にACK=6が来たら5と6を捨て、7は次回の再送対象として残します。
    while (!m_backlog.empty())
    {
        const std::uint16_t sequence = m_backlog.front().m_sequence;
        // ack自身、またはackより古い先頭だけを削除します。新しい先頭は未確認なので残します。
        if (sequence != _ack && !IsSequenceNewer(_ack, sequence))
        {
            break;
        }

        m_backlog.pop_front();
    }
}

/**
 * @brief 受信まとまりから次に必要な連続エントリだけを取り出します。
 * @details 次に必要な通番だけを出力へ追加して受信済み番号を進め、重複や欠番より先の通番は捨てます。
 * @param[in] _bundle 受信したReliableまとまりです。
 * @param[out] _out 取り出したエントリを追加する出力先です。
 */
void ReliableChannel::OnBundleReceived(
    const ReliableBundle& _bundle,
    std::vector<ReliableBundleEntry>& _out)
{
    for (const ReliableBundleEntry& entry : _bundle.m_entries)
    {
        // 初回に待つ番号は1、それ以降は最後に渡した番号+1です。
        // uint16_tへ戻すことで、65535の次は0として扱います。
        std::uint16_t expectedSequence = 1;
        if (m_hasReceivedSequence)
        {
            expectedSequence = static_cast<std::uint16_t>(m_lastReceivedSequence + 1);
        }

        if (entry.m_sequence != expectedSequence)
        {
            // 重複は二重適用しません。欠番より先もここでは保持せず、受領確認を進めないことで送信側の再送を待ちます。
            continue;
        }

        // 受理した1件ごとに最終番号を進めます。同じ束に次の番号があれば、このループ内で続けて渡せます。
        _out.push_back(entry);
        m_lastReceivedSequence = entry.m_sequence;
        m_hasReceivedSequence = true;
    }
}

/**
 * @brief 最後に処理したReliable通番をack値として返します。
 * @details 連続して受理した最後の通番を返し、まだ受理していなければ0を返します。
 * @return 最後に処理した通番です。未処理時は0です。
 */
std::uint16_t ReliableChannel::GetAckToSend() const
{
    if (m_hasReceivedSequence)
    {
        return m_lastReceivedSequence;
    }
    return 0;
}

/**
 * @brief 未ackバックログが上限を超えたか判定します。
 * @details ACK待ち履歴の件数を上限と比較し、上限ちょうどではなく超過した場合にtrueを返します。
 * @return 32件を超えている場合はtrueを返します。
 */
bool ReliableChannel::IsOverflowed() const
{
    // 上限ちょうどは許可し、超えた時点で障害扱いにします。切断などの判断は呼び出し側へ任せます。
    return m_backlog.size() > MAX_BACKLOG_SIZE;
}

/**
 * @brief 未ackバックログの件数を返します。
 * @details 送信後もACK待ちで残っている履歴の件数を返します。
 * @return 未ackバックログの件数です。
 */
std::size_t ReliableChannel::GetBacklogSize() const
{
    return m_backlog.size();
}
