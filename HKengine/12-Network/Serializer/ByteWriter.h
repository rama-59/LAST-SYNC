#pragma once

#include <cstdint>// uint8_t, uint16_t, uint32_t
#include <vector>// std::vector

#include <span>// std::span

/**
 * @brief バイト列にデータを書き込むためのクラスです。
 * 整数は上位バイトから格納します（ビッグエンディアン）。Read側も同じ順序で復元します。
 * 各Writeは末尾へ追記します。別メッセージに使い回す場合はClearで前の内容を消します。
 * メッセージごとの値・サイズ制限は、このクラスを使う各Serializerが検証します。
 */
class ByteWriter
{
public:
	// 空の送信用バッファを持つWriterを生成します。
	// 内部vectorを既定の状態で初期化し、先頭から書き込めるようにします。
	ByteWriter() = default;

	/**
	 * @brief バッファをクリアする
	 * @details 内部vectorを空にし、次の書き込みを新しいメッセージの先頭から始められる状態に戻します。
	 */
	void Clear();

	/**
	 * @brief 8ビット符号なし整数を書き込む
	 * @details 値を1バイトとして内部バッファの末尾へ追加します。
	 * @param _value 書き込む値
	 * @return 書き込みが成功した場合はtrue、失敗した場合はfalse
	 */
	bool WriteUInt8(uint8_t _value);

	/**
	 * @brief 16ビット符号なし整数を書き込む
	 * @details 上位・下位の順に2バイトへ分割し、内部バッファへ追加します。
	 * @param _value 書き込む値
	 * @return 書き込みが成功した場合はtrue、失敗した場合はfalse
	 */
	bool WriteUInt16(uint16_t _value);

	/**
	 * @brief 32ビット符号なし整数を書き込む
	 * @details 上位バイトから順に4バイトへ分割し、内部バッファへ追加します。
	 * @param _value 書き込む値
	 * @return 書き込みが成功した場合はtrue、失敗した場合はfalse
	 */
	bool WriteUInt32(uint32_t _value);

	/**
	 * @brief バッファを取得する
	 * @details 内部vectorへの読み取り専用参照を返します。Writerより長く保持する場合はコピーが必要です。
	 * @return バッファの参照
	 */
	const std::vector<uint8_t>& GetBuffer() const;

	/**
	 * @brief バッファのサイズを取得する
	 * @details 内部vectorの要素数を取得し、現在の送信データ長として返します。
	 * @return バッファのサイズ
	 */
	std::size_t GetSize() const;

	/**
	* @brief float値を書き込みます。
	* @details ビット列を32ビット整数へコピーし、WriteUInt32で上位バイト順に追加します。
	 * @param[in] _value 書き込む値です。
	 * @return 成功した場合はtrueを返します。
	 */
	bool WriteFloat(float _value);

	/**
	 * @brief bool値を書き込みます。
	 * @details falseを0、trueを1へ変換し、WriteUInt8で追加します。
	 * @param[in] _value 書き込む値です。
	 * @return 成功した場合はtrueを返します。
	 */
	bool WriteBool(bool _value);

	/**
	 * @brief バイト列を書き込みます。
	 * @details 受け取った範囲を変換せず末尾へコピーします。通信サイズ上限は呼び出し側で確認します。
	 * @param[in] _bytes 書き込むバイト列です。
	 * @return 成功した場合はtrueを返します。
	 */
	bool WriteBytes(std::span<const std::uint8_t> _bytes);

private:
	std::vector<uint8_t> m_buffer;
};