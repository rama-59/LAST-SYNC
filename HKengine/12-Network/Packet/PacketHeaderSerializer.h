#pragma once

#include <cstdint>// uint16_t, uint32_t

#include "PacketType.h"
#include "PacketHeader.h"

class ByteWriter;
class ByteReader;



/// @brief パケットヘッダーのシリアライズとデシリアライズを行う名前空間
namespace PacketHeaderSerializer
{
	// ヘッダーのサイズ（バイト単位）: type(1) + payloadSize(2) + reliableAck(2)
	constexpr uint32_t HEADER_SIZE =
		sizeof(uint8_t) + sizeof(uint16_t) + sizeof(uint16_t);
	constexpr uint32_t MAX_PAYLOAD_SIZE = 1200;  // ペイロードの最大サイズ（バイト単位）
    /**
	 * @brief パケットヘッダーを書き込む
	 * @details 種類と本文長を検証し、種類・本文サイズ・累積ACKの順に計5バイトを追加します。
	 * @param _writer 書き込み用のByteWriter
	 * @param _header 書き込むパケットヘッダー
	 * @return 書き込みが成功した場合はtrue、失敗した場合はfalse
	 */
    bool Write(ByteWriter& _writer, const PacketHeader& _header);

	/**
	* @brief パケットヘッダーを読み込む
	* @details 種類・本文長・累積ACKを読み、検証成功時だけ出力を更新します。本文は読み取りません。
	* @param _reader 読み込み用のByteReader
	* @param _header 読み込んだパケットヘッダーを格納する変数
	* @return 読み込みが成功した場合はtrue、失敗した場合はfalse
    */
    bool Read(ByteReader& _reader, PacketHeader& _header);

	/**
	 * @brief パケットの種類が有効かどうかを判定する
	 * @details switchに列挙した種類だけを許可し、それ以外の数値はfalseを返します。
	 * @param _type 判定するパケットの種類
	 * @return 有効なパケットの種類であればtrue、そうでなければfalse
	 */
	bool IsValidPacketType(const PACKET_TYPE _type);
}
