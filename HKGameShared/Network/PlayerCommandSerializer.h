#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "HKGameShared/Input/PlayerCommand.h"

class ByteWriter;
class ByteReader;

/**
 * @brief PlayerCommandのシリアライズとデシリアライズを行う名前空間です。
 */
namespace PlayerCommandSerializer
{
	constexpr std::uint32_t PAYLOAD_SIZE = 36;// PlayerCommandのシリアライズ後のペイロードサイズ（バイト単位）
	constexpr std::uint8_t MAX_BATCH_COMMANDS = 8; //!< 1パケットへ格納できる入力履歴数です。
	constexpr float MIN_AIM_PITCH_DEGREES = -89.0f;// 受理する照準Pitchの最小角度
	constexpr float MAX_AIM_PITCH_DEGREES = 89.0f;// 受理する照準Pitchの最大角度
	constexpr std::uint8_t BUTTON_JUMP = 1U << 0;// ボタンジャンプのビットフラグ
	constexpr std::uint8_t BUTTON_ATTACK = 1U << 1;// ボタン攻撃のビットフラグ
	constexpr std::uint8_t BUTTON_RELOAD = 1U << 2;// ボタンリロードのビットフラグ
	constexpr std::uint8_t BUTTON_AIM = 1U << 3;// ボタンADSのビットフラグ
	constexpr std::uint8_t BUTTON_CROUCH = 1U << 4;
	constexpr std::uint8_t BUTTON_SPRINT = 1U << 5;
	constexpr std::uint8_t VALID_BUTTON_MASK =
		BUTTON_JUMP | BUTTON_ATTACK | BUTTON_RELOAD | BUTTON_AIM | BUTTON_CROUCH | BUTTON_SPRINT;// 有効なボタンフラグのマスク

	/**
	 * @brief PlayerCommandをバイト列に書き込みます。
	 * @details 入力を検証し、ボタンをビット列、巻き戻し量を整数へ変換して一時バッファにまとめます。
	 * @param[in,out] _writer バイト列を書き込み先ByteWriterです。
	 * @param[in] _command 書き込むPlayerCommandです。
	 * @return 書き込みに成功した場合はtrueを返します。
	 */
	bool Write(ByteWriter& _writer, const PlayerCommand& _command);

	/**
	 * @brief バイト列からPlayerCommandを読み取ります。
	 * @details 長さ・ボタン・各値を検証し、巻き戻し量を復元してYawを正規化した後に出力を更新します。
	 * @param[in,out] _reader バイト列を読み取り先ByteReaderです。
	 * @param[out] _command 読み取ったPlayerCommandの出力先です。
	 * @return 読み取りと検証に成功した場合はtrueを返します。
	 * @note 失敗した場合、commandは変更しません。readerの読み取り位置は保障しない。
	 */
	bool Read(ByteReader& _reader, PlayerCommand& _command);

	/**
	 * @brief 直近のPlayerCommand一覧を1パケット用バイト列へ書き込みます。
	 * @details 件数と通番の順序を確認し、各入力を単体形式で一時バッファにまとめて追加します。
	 * @param[in,out] _writer 書き込み先です。
	 * @param[in] _commands 古い順に並べた入力履歴です。
	 * @return 1件以上を正常に書き込めた場合はtrueです。
	 */
	bool WriteBatch(ByteWriter& _writer, std::span<const PlayerCommand> _commands);

	/**
	 * @brief 1パケットからPlayerCommand履歴を読み取ります。
	 * @details 件数と全体長を確認し、入力ごとの復元と通番順の検証が成功した場合だけ出力を更新します。
	 * @param[in] _payload 読み取り元です。
	 * @param[out] _commands 古い順に復元した入力履歴です。
	 * @return 読み取りと検証に成功した場合はtrueです。
	 */
	bool ReadBatch(
		std::span<const std::uint8_t> _payload,
		std::vector<PlayerCommand>& _commands);

}


