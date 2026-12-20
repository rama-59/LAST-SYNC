// 【送信用バイト列の組み立て】
// Write系は内部vectorの末尾へ追加します。複数回呼ぶと、その順番でパケットの内容が並びます。
// 整数は上位バイトから送る形式です。例: 0x1234は[0x12, 0x34]になります。
// floatは整数への数値変換ではなく、ビット表現をUInt32として書き込みます。
// このクラスは値の意味や通信サイズ上限を判断せず、各SerializerとTransportがそれを検証します。

#include "ByteWriter.h"

#include <cstring> // std::memcpy

// 送信用バッファの内容を消去します。
// 内部vectorを空にし、次の書き込みを新しいメッセージの先頭から始められる状態に戻します。
void ByteWriter::Clear()
{
    m_buffer.clear();
}


// 8ビット符号なし整数を書き込みます。
// 値を1バイトとして内部バッファの末尾へ追加します。
bool ByteWriter::WriteUInt8(uint8_t _value)
{
    m_buffer.push_back(_value);
    return true;
}


// 16ビット符号なし整数を書き込みます。
// 上位・下位の順に2バイトへ分割し、内部バッファへ追加します。
bool ByteWriter::WriteUInt16(uint16_t _value)
{
    m_buffer.push_back(static_cast<uint8_t>((_value >> 8) & 0xFF));
    m_buffer.push_back(static_cast<uint8_t>(_value & 0xFF));
    return true;
}


// 32ビット符号なし整数を書き込みます。
// 上位バイトから順に4バイトへ分割し、内部バッファへ追加します。
bool ByteWriter::WriteUInt32(uint32_t _value)
{
    m_buffer.push_back(static_cast<uint8_t>((_value >> 24) & 0xFF));
    m_buffer.push_back(static_cast<uint8_t>((_value >> 16) & 0xFF));
    m_buffer.push_back(static_cast<uint8_t>((_value >> 8) & 0xFF));
    m_buffer.push_back(static_cast<uint8_t>(_value & 0xFF));
    return true;
}


// 組み立てた送信バイト列を参照します。
// 内部vectorへの読み取り専用参照を返します。Writerより長く保持する場合はコピーが必要です。
const std::vector<uint8_t>& ByteWriter::GetBuffer() const
{
    return m_buffer;
}


// 書き込み済みのバイト数を返します。
// 内部vectorの要素数を取得し、現在の送信データ長として返します。
size_t ByteWriter::GetSize() const
{
    return m_buffer.size();
}


// float値のビット表現を書き込みます。
// ビット列を32ビット整数へコピーし、WriteUInt32で上位バイト順に追加します。
bool ByteWriter::WriteFloat(float _value)
{
    static_assert(sizeof(float) == sizeof(std::uint32_t));

    std::uint32_t rawValue = 0;
    // 小数を整数へ丸めず、floatのビット表現をコピーしてから共通のバイト順で書きます。
    std::memcpy(&rawValue, &_value, sizeof(_value));

    return WriteUInt32(rawValue);
}



// bool値を通信向けの1バイトで書き込みます。
// falseを0、trueを1へ変換し、WriteUInt8で追加します。
bool ByteWriter::WriteBool(bool _value)
{
    return WriteUInt8(static_cast<std::uint8_t>(_value));
}



// 任意のバイト列を送信バッファへ追加します。
// 受け取った範囲を変換せず末尾へコピーします。通信サイズ上限は呼び出し側で確認します。
bool ByteWriter::WriteBytes(std::span<const std::uint8_t> _bytes)
{
    m_buffer.insert(m_buffer.end(), _bytes.begin(), _bytes.end());
    return true;
}
