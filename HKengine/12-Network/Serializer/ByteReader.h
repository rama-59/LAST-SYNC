#pragma once

#include <cstdint>// uint8_t, uint16_t, uint32_t
#include <cstddef>// size_t
#include <span>// std::span

/**
 * @brief バイト列からデータを読み込むためのクラスです。
 * 入力バッファは所有しません。読み取り中は呼び出し元でバッファを保持してください。
 * 整数はByteWriterと同じ上位バイト順で復元し、成功した読み取り分だけ位置を進めます。
 * 複数項目の途中で失敗しても位置は巻き戻らないため、失敗したメッセージは破棄します。
 */
class ByteReader
{
public:
	/**
	 * @brief コンストラクタ
	 * @details 元バッファのアドレスと長さを保持し、読み取り位置を先頭に設定します。
	 * @param _data 読み込むデータのポインタ
	 * @param _size 読み込むデータのサイズ
	 */
    ByteReader(const uint8_t* _data, size_t _size);

	/**
	* @brief 読み取り対象のバイト列からReaderを生成します。
	* @details spanのアドレスと長さをポインタ版へ渡します。元データの所有権は取得しません。
	* @param[in] _data 読み取り対象のバイト列です。
	*/
	explicit ByteReader(std::span<const std::uint8_t> _data);

	/**
	 * @brief 8ビット符号なし整数を読み込む
	 * @details 残量を確認して1バイトを出力し、成功時だけ読み取り位置を進めます。
	 * @param _value 読み込んだ値を格納する変数
	 * @return 読み込みが成功した場合はtrue、失敗した場合はfalse
	 */
    bool ReadUInt8(uint8_t& _value);

	/**
	* @brief 16ビット符号なし整数を読み込む
	* @details 残量を確認して上位バイト順の2バイトを結合し、読み取り位置を2進めます。
	* @param _value 読み込んだ値を格納する変数
	* @return 読み込みが成功した場合はtrue、失敗した場合はfalse
	*/
    bool ReadUInt16(uint16_t& _value);

	/**
	* @brief 32ビット符号なし整数を読み込む
	* @details 残量を確認して上位バイト順の4バイトを結合し、読み取り位置を4進めます。
	* @param _value 読み込んだ値を格納する変数
	* @return 読み込みが成功した場合はtrue、失敗した場合はfalse
	*/
    bool ReadUInt32(uint32_t& _value);

	/**
	 * @brief 残りのデータサイズを取得する
	 * @details 全体の長さから現在位置を引き、末尾に達している場合は0を返します。
	 * @return 残りのデータサイズ
	 */
    size_t GetRemainingSize() const;

	/**
	* @brief float値を読み取ります。
	* @details 32ビット整数として読み取り、数値変換せずビット表現を出力先へコピーします。
	 * @param[out] _value 読み取った値を格納します。
	 * @return 成功した場合はtrueを返します。
	 */
	bool ReadFloat(float& _value);

	/**
	 * @brief bool値を読み取ります。
	 * @details 読み取った値が0ならfalse、非ゼロならtrueとして出力します。
	 * @param[out] _value 読み取った値を格納します。
	 * @return 成功した場合はtrueを返します。
	 */
	bool ReadBool(bool& _value);

	/**
	* @brief 指定されたバイト数を読み取ります。
	* @details 残量を確認して領域の長さ分をコピーし、その分だけ読み取り位置を進めます。
	 * @param[out] _bytes 読み取ったデータを格納する領域です。
	 * @return 読み取りに成功した場合はtrueを返します。
	 */
	bool ReadBytes(std::span<std::uint8_t> _bytes);

	/**
	* @brief 指定されたサイズのバイト列をビューとして読み取ります。
	* @details 残量を確認して指定範囲のビューを返し、位置を進めます。元データの有効期間に依存します。
	* @param[out] _out 読み取ったバイト列を参照するspanです。
	* @param[in] _size 読み取るバイト数です。
	* @return 読み取りに成功した場合はtrue、失敗した場合はfalseを返します。
	* @note outはByteReaderへ渡した元データが有効な間だけ使用できます。
	*/
	bool ReadBytes(std::span<const std::uint8_t>& _out,std::size_t _size);

private:
	/**
	* @brief 指定されたサイズのデータを読み込むことができるかどうかを確認する
	* @details バッファが存在し、現在位置からの読み取り範囲が全体の長さに収まるかを判定します。
	* @param _size 確認するデータのサイズ
	* @return 読み込みが可能であればtrue、そうでなければfalse
	*/
    bool CanRead(size_t _size) const;

private:
    const uint8_t* m_data = nullptr;
    size_t m_size = 0;
    size_t m_offset = 0;
};