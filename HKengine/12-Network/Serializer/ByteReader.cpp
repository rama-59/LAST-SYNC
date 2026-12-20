// 【受信バイト列の読み取り位置】
// m_dataは元バッファ、m_sizeは全体の長さ、m_offsetは次に読む位置です。
// ReadUInt16なら2バイト読み、成功時だけm_offsetを2進めます。残量不足なら値と位置を更新しません。
// 複数項目を読む途中で失敗しても、それ以前に成功した読み取り位置までは巻き戻しません。
// 複合データの出力を途中状態にしないための一時変数は、各Serializer側で用意します。

#include "ByteReader.h"

#include <cstring> // std::memcpy

// 受信バッファを参照するReaderを初期化します。
// 元バッファのアドレスと長さを保持し、読み取り位置を先頭に設定します。
ByteReader::ByteReader(const uint8_t* _data, size_t _size)
    : m_data(_data)
    , m_size(_size)
    , m_offset(0)
{}

// spanから受信データのReaderを初期化します。
// spanのアドレスと長さをポインタ版へ渡します。元データの所有権は取得しません。
ByteReader::ByteReader(std::span<const std::uint8_t> _data)
    : ByteReader(_data.data(), _data.size())
{}

// 指定バイト数を読み取れるか確認します。
// バッファが存在し、現在位置からの読み取り範囲が全体の長さに収まるかを判定します。
bool ByteReader::CanRead(size_t _size) const
{
    return m_data != nullptr && m_offset + _size <= m_size;
}

// 8ビット符号なし整数を読み取ります。
// 残量を確認して1バイトを出力し、成功時だけ読み取り位置を進めます。
bool ByteReader::ReadUInt8(uint8_t& _value)
{
    if (!CanRead(1))
    {
        return false;
    }

    _value = m_data[m_offset];
    m_offset += 1;

    return true;
}

// 16ビット符号なし整数を読み取ります。
// 残量を確認して上位バイト順の2バイトを結合し、読み取り位置を2進めます。
bool ByteReader::ReadUInt16(uint16_t& _value)
{
    if (!CanRead(2))
    {
        return false;
    }

    // 例: [0x12, 0x34]なら0x12を8ビット左へ動かし、0x34とORして0x1234へ戻します。
    _value =
        (static_cast<uint16_t>(m_data[m_offset]) << 8) |
        (static_cast<uint16_t>(m_data[m_offset + 1]));

    m_offset += 2;

    return true;
}

// 32ビット符号なし整数を読み取ります。
// 残量を確認して上位バイト順の4バイトを結合し、読み取り位置を4進めます。
bool ByteReader::ReadUInt32(uint32_t& _value)
{
    if (!CanRead(4))
    {
        return false;
    }

    _value =
        (static_cast<uint32_t>(m_data[m_offset]) << 24) |
        (static_cast<uint32_t>(m_data[m_offset + 1]) << 16) |
        (static_cast<uint32_t>(m_data[m_offset + 2]) << 8) |
        (static_cast<uint32_t>(m_data[m_offset + 3]));

    m_offset += 4;

    return true;
}

// 未読み取りのバイト数を返します。
// 全体の長さから現在位置を引き、末尾に達している場合は0を返します。
size_t ByteReader::GetRemainingSize() const
{
    if (m_offset >= m_size)
    {
        return 0;
    }

    return m_size - m_offset;
}

// 通信上のビット列からfloat値を復元します。
// 32ビット整数として読み取り、数値変換せずビット表現を出力先へコピーします。
bool ByteReader::ReadFloat(float& _value)
{
    static_assert(sizeof(float) == sizeof(std::uint32_t));

    std::uint32_t rawValue = 0;
    if (!ReadUInt32(rawValue))
    {
        return false;
    }

    // 数値として整数をfloatへ変換するのではなく、送信されたビット列をそのまま復元します。
    std::memcpy(&_value, &rawValue, sizeof(_value));
    return true;
}

// 1バイトからbool値を読み取ります。
// 読み取った値が0ならfalse、非ゼロならtrueとして出力します。
bool ByteReader::ReadBool(bool& _value)
{
    std::uint8_t rawValue = 0;
    if (!ReadUInt8(rawValue))
    {
        return false;
    }

    // この汎用Readerは非ゼロをtrueとします。0/1だけを許す通信形式ではSerializer側で検証します。
    _value = rawValue != 0;
    return true;
}

// 指定された出力領域へ受信バイト列をコピーします。
// 残量を確認して領域の長さ分をコピーし、その分だけ読み取り位置を進めます。
bool ByteReader::ReadBytes(std::span<std::uint8_t> _bytes)
{
	if (!CanRead(_bytes.size()))// 読み込むサイズが残りのデータサイズを超えている場合
    {
        return false;
    }

    std::memcpy(_bytes.data(), m_data + m_offset, _bytes.size());
    m_offset += _bytes.size();

    return true;
}

// 受信バッファの一部を参照するspanを取得します。
// 残量を確認して指定範囲のビューを返し、位置を進めます。元データの有効期間に依存します。
bool ByteReader::ReadBytes(
    std::span<const std::uint8_t>& _out,
    std::size_t _size)
{
    if (!CanRead(_size))
    {
        return false;
    }

    // コピー版のReadBytesと異なり、元バッファの一部を借りるだけです。
    // outの有効期間は元バッファに依存し、Readerの破棄によって延長されることはありません。
    _out = std::span<const std::uint8_t>(
        m_data + m_offset,
        _size);

    m_offset += _size;

    return true;
}