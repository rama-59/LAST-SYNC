// 【Reliableの束をバイト列にする】
// 1つのUDP本文へ複数のメッセージをまとめます。各メッセージには元の種類・通番・本文長を付けます。
// Writeはサイズ上限に収まる先頭部分を作り、Readはその件数と各本文長を読み取って復元します。
// 通番の重複や欠番の判断はここでは行わず、復元後のReliableChannelへ任せます。

#include "ReliableBundleSerializer.h"

#include <limits>
#include <utility>

#include "12-Network/Packet/PacketHeaderSerializer.h"
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

namespace
{
    // Reliableの束に格納できる種類か確認します。
    // 有効なPacketTypeのうちReliable自体を除き、束の入れ子を防ぎます。
    bool IsValidInnerPacketType(PACKET_TYPE _packetType)
    {
        // Reliableの中にさらにReliableを入れる入れ子形式は、このプロトコルでは扱いません。
        return _packetType != PACKET_TYPE::RELIABLE
            && PacketHeaderSerializer::IsValidPacketType(_packetType);
    }
}

namespace ReliableBundleSerializer
{
    // Reliableメッセージをサイズ上限までまとめて書き込みます。
    // 入力順に通番・種類・本文長・本文を詰め、収まった件数を先頭に付けて出力先へ追加します。
    bool Write(
        ByteWriter& _writer,
        std::span<const ReliableBundleEntry> _entries)
    {
        if (_entries.empty())
        {
            return false;
        }

        // 形式は「件数1バイト + [通番2 / 種別1 / 本文サイズ2 / 本文]の繰り返し」です。
        // 件数が確定してから先頭へ書けるよう、まずエントリ部分を別バッファで組み立てます。
        ByteWriter entriesWriter;
        std::size_t writtenEntryCount = 0;
        for (const ReliableBundleEntry& entry : _entries)
        {
            if (!IsValidInnerPacketType(entry.m_packetType)
                || entry.m_payload.size() > std::numeric_limits<std::uint16_t>::max())
            {
                return false;
            }

            // 上限で打ち切り、収まらないエントリは次回以降に回します。
            // 未ACKの古い順に詰めることで、受信側が次に必要とする通番を優先します。
            const std::size_t entrySize = ENTRY_OVERHEAD + entry.m_payload.size();
            if (entriesWriter.GetSize() + sizeof(std::uint8_t) + entrySize
                > MAX_PAYLOAD_SIZE)
            {
                break;
            }

            if (!entriesWriter.WriteUInt16(entry.m_sequence))
            {
                return false;
            }
            if (!entriesWriter.WriteUInt8(static_cast<std::uint8_t>(entry.m_packetType)))
            {
                return false;
            }
            if (!entriesWriter.WriteUInt16(
                    static_cast<std::uint16_t>(entry.m_payload.size())))
            {
                return false;
            }
            if (!entriesWriter.WriteBytes(entry.m_payload))
            {
                return false;
            }

            ++writtenEntryCount;
            if (writtenEntryCount == std::numeric_limits<std::uint8_t>::max())
            {
                break;
            }
        }

        // 先頭の1件すら収まらない場合は空の束を送らず、組み立て失敗として呼び出し側へ返します。
        if (writtenEntryCount == 0)
        {
            return false;
        }

        ByteWriter bundleWriter;
        if (!bundleWriter.WriteUInt8(static_cast<std::uint8_t>(writtenEntryCount)))
        {
            return false;
        }
        if (!bundleWriter.WriteBytes(entriesWriter.GetBuffer()))
        {
            return false;
        }

        _writer.WriteBytes(bundleWriter.GetBuffer());
        return _writer.GetSize() <= MAX_PAYLOAD_SIZE;
    }

    // Reliableの束から各メッセージを復元します。
    // 件数・種類・本文長を検証して本文をコピーし、余剰データがなければ束を出力します。
    bool Read(
        std::span<const std::uint8_t> _payload,
        ReliableBundle& _bundle)
    {
        if (_payload.empty() || _payload.size() > MAX_PAYLOAD_SIZE)
        {
            return false;
        }

        ByteReader reader(_payload);
        std::uint8_t entryCount = 0;
        if (!reader.ReadUInt8(entryCount))
        {
            return false;
        }
        if (entryCount == 0)
        {
            return false;
        }

        // 不正な後続エントリで失敗した際に、一部だけ復元した結果を呼び出し元へ残さないようにします。
        ReliableBundle restoredBundle;
        restoredBundle.m_entries.reserve(entryCount);
        for (std::uint8_t index = 0; index < entryCount; ++index)
        {
            ReliableBundleEntry entry;
            std::uint8_t packetType = 0;
            std::uint16_t payloadSize = 0;
            std::span<const std::uint8_t> entryPayload;

            if (!reader.ReadUInt16(entry.m_sequence))
            {
                return false;
            }
            if (!reader.ReadUInt8(packetType))
            {
                return false;
            }
            if (!reader.ReadUInt16(payloadSize))
            {
                return false;
            }

            entry.m_packetType = static_cast<PACKET_TYPE>(packetType);
            if (!IsValidInnerPacketType(entry.m_packetType))
            {
                return false;
            }
            if (!reader.ReadBytes(entryPayload, payloadSize))
            {
                return false;
            }

            // entryPayloadは受信バッファの参照なので、返却するエントリへ所有権のあるコピーを作ります。
            entry.m_payload.assign(entryPayload.begin(), entryPayload.end());
            restoredBundle.m_entries.push_back(std::move(entry));
        }

        // 件数どおり読んだ後にバイトが余る場合も不正です。サイズ不足だけでなく形式の食い違いを検出します。
        if (reader.GetRemainingSize() != 0)
        {
            return false;
        }

        _bundle = std::move(restoredBundle);
        return true;
    }
}
