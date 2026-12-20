#pragma once

#include <cstdint>

#include "HKGameShared/World/WorldSnapshot.h"
#include "12-Network/Packet/PacketHeaderSerializer.h"

class ByteReader;
class ByteWriter;

/**
 * @brief WorldSnapshotのシリアライズとデシリアライズを行う名前空間です。
 */
namespace SnapshotSerializer
{
    constexpr std::uint32_t SNAPSHOT_HEADER_SIZE = 15;
    constexpr std::uint32_t TRANSFORM_ENTRY_SIZE = 44;
    constexpr std::uint32_t PLAYER_STATE_ENTRY_SIZE = 57;
    constexpr std::uint8_t MAX_PLAYER_STATE_COUNT = 20;

    constexpr std::uint16_t MAX_TRANSFORM_COUNT =
        static_cast<std::uint16_t>(
            (PacketHeaderSerializer::MAX_PAYLOAD_SIZE
                - SNAPSHOT_HEADER_SIZE)
            / TRANSFORM_ENTRY_SIZE);

    /**
     * @brief WorldSnapshotをバイト列へ書き込みます。
     * @details 全体を検証し、試合情報・件数・Transform・プレイヤー状態を一時領域に書いてサイズ確認後に追加します。
     * @param[in,out] _writer 書き込み先のByteWriterです。
     * @param[in] _snapshot 書き込むWorldSnapshotです。
     * @return 書き込みに成功した場合はtrueを返します。
     */
    bool Write(ByteWriter& _writer, const WorldSnapshot& _snapshot);

    /**
     * @brief バイト列からWorldSnapshotを読み取ります。
     * @details 件数から本文長を検証して各状態を読み、ID重複や試合状態の検証成功時だけ出力を更新します。
     * @param[in,out] _reader 読み取り元のByteReaderです。
     * @param[out] _snapshot 読み取ったWorldSnapshotです。
     * @return 読み取りと検証に成功した場合はtrueを返します。
     * @note 失敗した場合、snapshotは変更しません。readerの読み取り位置は保証しません。
     */
    bool Read(ByteReader& _reader, WorldSnapshot& _snapshot);
}
