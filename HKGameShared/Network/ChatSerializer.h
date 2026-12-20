#pragma once

#include <cstddef>
#include <span>
#include <string>

#include "01-Core/ClientId.h"

class ByteWriter;

/**
 * @brief チャット送受信に使用するメッセージです。
 */
struct ChatMessage
{
    ClientId m_senderId = INVALID_CLIENT_ID;
    std::string m_text;
};

/**
 * @brief ChatMessageのペイロードをシリアライズします。
 */
namespace ChatSerializer
{
    inline constexpr std::size_t MAX_CHAT_TEXT_LENGTH = 512;

    /**
     * @brief ChatMessageをペイロードへ書き込みます。
     * @details 文字列のバイト数を制限内か確認し、送信者ID・文字列長・本文を一時バッファから追加します。
     * @param[out] _writer シリアライズ結果を書き込むWriterです。
     * @param[in] _message 書き込むチャットメッセージです。
     * @return 書き込みに成功した場合はtrueを返します。
     */
    bool Write(ByteWriter& _writer, const ChatMessage& _message);

    /**
     * @brief ペイロードからChatMessageを読み取ります。
     * @details 送信者IDと文字列長を読み、残量との一致を確認して文字列をコピーし、出力を更新します。
     * @param[in] _payload 読み取るペイロードです。
     * @param[out] _message 読み取ったチャットメッセージです。
     * @return 読み取りと検証に成功した場合はtrueを返します。
     */
    bool Read(
        std::span<const std::uint8_t> _payload,
        ChatMessage& _message);
}
