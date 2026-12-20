#pragma once

#include <cstdint>
#include <cstddef>
#include <span>
#include <string>

#include <01-Core/ClientId.h>
#include <01-Core/UserId.h>
#include <12-Network/UserName.h>
#include <12-Network/Serializer/ByteReader.h>
#include <12-Network/Serializer/ByteWriter.h>

/**
* @brief クライアントからサーバーに送る接続要求
*/
struct Handshake
{
	std::uint16_t m_protocolVersion = 0;
    std::string m_userName = "Player";
    UserId m_userId{};
    bool m_isGuest = true;
    std::uint64_t m_connectionNonce = 0;
};

/**
 * @brief サーバーからクライアントへ返す接続応答です。
 */
struct HandshakeAck
{
    ClientId m_assignedClientId = INVALID_CLIENT_ID;
    std::uint32_t m_serverTick = 0;
    std::string m_assignedUserName = "Player";
    std::uint64_t m_mapFingerprint = 0; //!< サーバーが実際に読み込んだマップの互換性識別値です。
    std::uint64_t m_snapshotStreamId = 0; //!< Nonzero per-connection v28 snapshot stream.
};

/**
* @brief HandShake関連ペイロードをシリアライズします。
*/
namespace HandshakeSerializer
{
    constexpr std::size_t USER_ID_SIZE = 16;
    constexpr std::size_t GUEST_FLAG_SIZE = 1;
    constexpr std::size_t CONNECTION_NONCE_SIZE = 8;
    constexpr std::size_t HANDSHAKE_HEADER_SIZE = 3;
    constexpr std::size_t HANDSHAKE_MIN_PAYLOAD_SIZE =
        HANDSHAKE_HEADER_SIZE + USER_ID_SIZE + GUEST_FLAG_SIZE + CONNECTION_NONCE_SIZE;
    constexpr std::size_t HANDSHAKE_ACK_HEADER_SIZE = 26;
    /**
    * @brief Handshakeを書き込みます
    * @details 名前・UserId・nonceを検証し、通信版やゲスト区分とともに一時バッファへまとめて追加します。
    * @param[out] _writer 書き込み先です
    * @param[in] _handshake 書き込む接続要求です
    * @return 成功した場合はtrueを返す
    */
    bool Write(ByteWriter& _writer,
        const Handshake& _handshake);

    /**
    * @brief HandShakeをよみとります
    * @details 名前・ID・ゲスト区分・nonceと末尾までの消費を検証し、成功時だけ要求を出力します。
    * @param[out] _payload 読み取るペイロード
    * @param[in] _handshake 読み取り結果です。
    * @return 正常なペイロードの場合にtrueを返す
    */
    bool Read(std::span<const std::uint8_t> _payload,
        Handshake& _handshake);

    /**
     * @brief HandshakeAckを書き込みます。
     * @details 割り当てIDと名前を検証し、サーバーTickと長さ付きの名前を一時バッファにまとめて追加します。
     * @param[out] _writer 書き込み先です。
     * @param[in] _handshakeAck 書き込む接続応答です。
     * @return 成功した場合はtrueを返します。
     */
    bool WriteAck(
        ByteWriter& _writer,
        const HandshakeAck& _handshakeAck);

    /**
     * @brief HandshakeAckを読み取ります。
     * @details 割り当てID・Tick・名前を復元し、名前と長さの検証成功時だけ応答を更新します。
     * @param[in] _payload 読み取るペイロードです。
     * @param[out] _handshakeAck 読み取り結果です。
     * @return 正常なペイロードの場合はtrueを返します。
     */
    bool ReadAck(
        std::span<const std::uint8_t> _payload,
        HandshakeAck& _handshakeAck);
}
