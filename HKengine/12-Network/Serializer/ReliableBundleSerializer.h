#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "12-Network/Packet/PacketType.h"

class ByteWriter;

/**
 * @brief Reliableまとまりへ格納する1メッセージ分の情報です。
 */
struct ReliableBundleEntry
{
    std::uint16_t m_sequence = 0;
    PACKET_TYPE m_packetType = PACKET_TYPE::NONE;
    std::vector<std::uint8_t> m_payload;
};

/**
 * @brief Reliableまとまりの復元結果です。
 */
struct ReliableBundle
{
    std::vector<ReliableBundleEntry> m_entries;
};

/**
 * @brief Reliableメッセージまとまりのシリアライズを行う名前空間です。
 */
namespace ReliableBundleSerializer
{
    inline constexpr std::size_t MAX_PAYLOAD_SIZE = 1200;
    inline constexpr std::size_t ENTRY_OVERHEAD = 5;

    /**
     * @brief Reliableまとまりをペイロードへ書き込みます。
     * @details 入力順に通番・種類・本文長・本文を詰め、収まった件数を先頭に付けて出力先へ追加します。
     * @param[out] _writer シリアライズ結果を書き込むWriterです。
     * @param[in] _entries 古い通番順に並んだエントリです。
     * @return 1件以上を書き込めた場合はtrueを返します。
     * @note サイズ上限を超える新しいエントリは書き込まず、古い順の連続列だけを採用します。
     */
    bool Write(
        ByteWriter& _writer,
        std::span<const ReliableBundleEntry> _entries);

    /**
     * @brief Reliableまとまりのペイロードを読み取ります。
     * @details 件数・種類・本文長を検証して本文をコピーし、余剰データがなければ束を出力します。
     * @param[in] _payload 読み取るペイロードです。
     * @param[out] _bundle 復元したまとまりです。
     * @return 読み取りと検証に成功した場合はtrueを返します。
     */
    bool Read(
        std::span<const std::uint8_t> _payload,
        ReliableBundle& _bundle);
}
