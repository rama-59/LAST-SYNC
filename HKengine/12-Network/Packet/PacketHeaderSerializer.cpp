// 【全パケット共通の先頭部分】
// ヘッダーは本文を読むための案内です。typeで本文の読み方を選び、payloadSizeで本文の長さを確認します。
// reliableAckは「こちらが相手から連続して受理したReliable通番」で、本文とは独立した受信確認です。
// WriteとReadの項目順は必ず対にします。このファイルではヘッダーだけを処理し、本文は読み書きしません。

#include "PacketHeaderSerializer.h"

#include "12-Network/Serializer/ByteWriter.h"
#include "12-Network/Serializer/ByteReader.h"

namespace PacketHeaderSerializer
{
	
    // パケット共通ヘッダーを書き込みます。
    // 種類と本文長を検証し、種類・本文サイズ・累積ACKの順に計5バイトを追加します。
    bool Write(ByteWriter& _writer, const PacketHeader& _header)
    {
        if (!IsValidPacketType(_header.m_type))
        {
            return false;
        }

        if (_header.m_payloadSize > MAX_PAYLOAD_SIZE)
        {
            return false;
        }

        // 通信上の並びは種別1バイト、本文サイズ2バイト、累積ACK2バイトの計5バイトです。
        // 構造体を直接コピーせず、パディングやCPUのバイト順に依存しない形式にします。
        if (!_writer.WriteUInt8(static_cast<uint8_t>(_header.m_type)))
        {
            return false;
        }
        if (!_writer.WriteUInt16(_header.m_payloadSize))
        {
            return false;
        }
        return _writer.WriteUInt16(_header.m_reliableAck);
    }

	
    // パケット共通ヘッダーを読み取ります。
    // 種類・本文長・累積ACKを読み、検証成功時だけ出力を更新します。本文は読み取りません。
    bool Read(ByteReader& _reader, PacketHeader& _header)
    {
        uint8_t type = 0;
        uint16_t payloadSize = 0;
        uint16_t reliableAck = 0;

        if (!_reader.ReadUInt8(type))
        {
            return false;
        }

        // enumへのキャストだけでは未定義の数値も作れてしまうため、許可した種類かを別途確認します。
        const PACKET_TYPE packetType = static_cast<PACKET_TYPE>(type);
        if (!IsValidPacketType(packetType))
        {
            return false;
        }

        if (!_reader.ReadUInt16(payloadSize))
        {
            return false;
        }
        if (payloadSize > MAX_PAYLOAD_SIZE)
        {
            return false;
        }

        if (!_reader.ReadUInt16(reliableAck))
        {
            return false;
        }

        // 全項目の検証後に出力を更新します。本文が宣言サイズどおりかはTransport側で照合します。
        _header.m_type = packetType;
        _header.m_payloadSize = payloadSize;
        _header.m_reliableAck = reliableAck;

        return true;
    }

	
    // パケットの種類が受理対象か判定します。
    // ここでは種別番号だけを検証します。現在の接続状態で処理できるかと、本文の検証は上位層が担当します。
    bool IsValidPacketType(const PACKET_TYPE _type)
    {
        switch (_type)
        {
        case PACKET_TYPE::HANDSHAKE:
        case PACKET_TYPE::HANDSHAKE_ACK:
        case PACKET_TYPE::REJECT:
        case PACKET_TYPE::PLAYER_COMMAND:
        case PACKET_TYPE::TRANSFORM_SNAPSHOT:
        case PACKET_TYPE::SCOREBOARD_PART:
    case PACKET_TYPE::WORLD_SNAPSHOT_PART:
    case PACKET_TYPE::WORLD_SNAPSHOT:
        case PACKET_TYPE::PROJECTILE_SPAWN:
        case PACKET_TYPE::PROJECTILE_IMPACT:
        case PACKET_TYPE::PLAYER_KILLED:
        case PACKET_TYPE::SHOT_TRACE:
        case PACKET_TYPE::DAMAGE_APPLIED:
        case PACKET_TYPE::PING:
        case PACKET_TYPE::PONG:
        case PACKET_TYPE::COMBAT_EVENTS:
        case PACKET_TYPE::QUANTIZED_SNAPSHOT:
        case PACKET_TYPE::ENTITY_DEFINITIONS:
        case PACKET_TYPE::PLAYER_METADATA:
        case PACKET_TYPE::PLAYER_IDENTITY:
        case PACKET_TYPE::QUANTIZED_SHOT_TRACE:
        case PACKET_TYPE::SNAPSHOT_BASELINE_REQUEST:
        case PACKET_TYPE::SNAPSHOT_EVENTS:
        case PACKET_TYPE::MATCH_STATUS:
        case PACKET_TYPE::RELIABLE:
        case PACKET_TYPE::DISCONNECT:
        case PACKET_TYPE::RUNTIME_NETWORK_SETTINGS:
        case PACKET_TYPE::RELIABLE_ACK:
        case PACKET_TYPE::CHAT:
            return true;

        default:
            return false;
        }
    }
}
