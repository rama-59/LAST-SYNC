#include "ChatSerializer.h"

#include <cstdint>
#include <limits>
#include <utility>

#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

namespace ChatSerializer
{
    // チャットメッセージを通信本文へ書き込みます。
    // 文字列のバイト数を制限内か確認し、送信者ID・文字列長・本文を一時バッファから追加します。
    bool Write(ByteWriter& _writer, const ChatMessage& _message)
    {
        // 通信上の長さはUTF-8のバイト数として扱い、許容サイズと長さ欄の表現範囲を確認します。
        if (_message.m_text.size() > MAX_CHAT_TEXT_LENGTH
            || _message.m_text.size() > std::numeric_limits<std::uint16_t>::max())
        {
            return false;
        }

        // 送信者ID・本文長・文字列を一時領域へまとめ、書き込み成功後に出力先へ追加します。
        ByteWriter temporaryWriter;
        const auto textBytes = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(_message.m_text.data()),
            _message.m_text.size());

        if (!temporaryWriter.WriteUInt32(_message.m_senderId))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt16(
                static_cast<std::uint16_t>(_message.m_text.size())))
        {
            return false;
        }
        if (!temporaryWriter.WriteBytes(textBytes))
        {
            return false;
        }

        return _writer.WriteBytes(temporaryWriter.GetBuffer());
    }

    // 通信本文からチャットメッセージを復元します。
    // 送信者IDと文字列長を読み、残量との一致を確認して文字列をコピーし、出力を更新します。
    bool Read(
        std::span<const std::uint8_t> _payload,
        ChatMessage& _message)
    {
        ByteReader reader(_payload);
        ChatMessage restoredMessage;
        std::uint16_t textLength = 0;

        // 長さ欄と残りのバイト数を一致させ、本文の欠損や余分な末尾データを拒否します。
        if (!reader.ReadUInt32(restoredMessage.m_senderId))
        {
            return false;
        }
        if (!reader.ReadUInt16(textLength))
        {
            return false;
        }
        if (textLength > MAX_CHAT_TEXT_LENGTH || reader.GetRemainingSize() != textLength)
        {
            return false;
        }

        std::span<const std::uint8_t> textBytes;

        if (!reader.ReadBytes(textBytes, textLength))
        {
            return false;
        }
        if (reader.GetRemainingSize() != 0)
        {
            return false;
        }

        // 受信バッファの参照から所有する文字列へコピーします。空の本文は明示的に空文字へ戻します。
        if (textBytes.empty())
        {
            restoredMessage.m_text.clear();
        }
        else
        {
            restoredMessage.m_text.assign(
                reinterpret_cast<const char*>(textBytes.data()),
                textBytes.size());
        }

        _message = std::move(restoredMessage);
        return true;
    }
}
