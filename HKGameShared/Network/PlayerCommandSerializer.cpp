#include "PlayerCommandSerializer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

namespace
{
    constexpr float VIEW_DELAY_QUANTIZATION = 256.0f;

    // 巻き戻し量を1/256 Tick単位の16ビット整数へ変換します。
    // 非有限値と非正値は0とし、表現可能な上限に抑えた値を256倍して丸めます。
    std::uint16_t QuantizeViewDelayTicks(float _viewDelayTicks)
    {
        if (!std::isfinite(_viewDelayTicks) || _viewDelayTicks <= 0.0f)
        {
            return 0;
        }

        // 16ビットに収まるTick数へ制限してから丸め、量子化時のあふれを防ぎます。
        const float clampedTicks = (std::min)(
            _viewDelayTicks,
            static_cast<float>((std::numeric_limits<std::uint16_t>::max)())
                / VIEW_DELAY_QUANTIZATION);
        return static_cast<std::uint16_t>(std::lround(
            clampedTicks * VIEW_DELAY_QUANTIZATION));
    }

    // 量子化された巻き戻し量をTick数へ戻します。
    // 16ビット整数をfloatへ変換して256で割り、小数を含むTick数を返します。
    float DequantizeViewDelayTicks(std::uint16_t _quantizedDelay)
    {
        return static_cast<float>(_quantizedDelay) / VIEW_DELAY_QUANTIZATION;
    }

    // プレイヤー入力が通信可能な値か確認します。
    // クライアントIDと移動・照準値の有限性を確認し、照準Pitchが許可範囲内か検証します。
    bool IsValidCommand(const PlayerCommand& _command)
    {
        return IsValidClientId(_command.m_clientId)
            && std::isfinite(_command.m_moveX)
            && std::isfinite(_command.m_moveY)
            && std::isfinite(_command.m_moveZ)
            && std::isfinite(_command.m_aimYawDegrees)
            && std::isfinite(_command.m_aimPitchDegrees)
            && _command.m_aimPitchDegrees >= PlayerCommandSerializer::MIN_AIM_PITCH_DEGREES
            && _command.m_aimPitchDegrees <= PlayerCommandSerializer::MAX_AIM_PITCH_DEGREES;
    }

    // 照準Yawを-180度以上180度未満へ揃えます。
    // 360度の剰余を求め、負の剰余を補正してから180度を引きます。
    float NormalizeYawDegrees(float _yawDegrees)
    {
        float normalizedYaw = std::fmod(_yawDegrees + 180.0f, 360.0f);
        if (normalizedYaw < 0.0f)
        {
            normalizedYaw += 360.0f;
        }
        return normalizedYaw - 180.0f;
    }

    // 入力ボタンに未定義のビットがないか確認します。
    // 有効ビットのマスクを反転してANDを取り、残るビットが0か判定します。
    bool IsValidButtons(std::uint8_t _buttons)
    {
        return (_buttons & ~PlayerCommandSerializer::VALID_BUTTON_MASK) == 0;
    }
}

namespace PlayerCommandSerializer
{
    // プレイヤー入力を固定長の本文へ書き込みます。
    // 入力を検証し、ボタンをビット列、巻き戻し量を整数へ変換して一時バッファにまとめます。
    bool Write(ByteWriter& _writer, const PlayerCommand& _command)
    {
        if (!IsValidCommand(_command))
        {
            return false;
        }

        // 複数のON/OFF入力を1バイトの各ビットへまとめ、通信サイズを固定します。
        std::uint8_t buttons = 0;

        if (_command.m_jump)
        {
            buttons |= BUTTON_JUMP;
        }

        if (_command.m_attack)
        {
            buttons |= BUTTON_ATTACK;
        }

        if (_command.m_reload)
        {
            buttons |= BUTTON_RELOAD;
        }

        if (_command.m_aim)
        {
            buttons |= BUTTON_AIM;
        }

        if (_command.m_crouch) buttons |= BUTTON_CROUCH;
        if (_command.m_sprint) buttons |= BUTTON_SPRINT;

        ByteWriter temporaryWriter;

        // 識別情報と連続値に、圧縮したボタン・表示遅延・試合の入力世代を付けて固定長にまとめます。
        if (!temporaryWriter.WriteUInt32(_command.m_clientId))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(_command.m_commandSequence))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(_command.m_tick))
        {
            return false;
        }
        if (!temporaryWriter.WriteFloat(_command.m_moveX))
        {
            return false;
        }
        if (!temporaryWriter.WriteFloat(_command.m_moveY))
        {
            return false;
        }
        if (!temporaryWriter.WriteFloat(_command.m_moveZ))
        {
            return false;
        }
        if (!temporaryWriter.WriteFloat(_command.m_aimYawDegrees))
        {
            return false;
        }
        if (!temporaryWriter.WriteFloat(_command.m_aimPitchDegrees))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt8(buttons))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt16(
                QuantizeViewDelayTicks(_command.m_viewDelayTicks)))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt8(_command.m_matchInputEpoch))
        {
            return false;
        }

        // 形式定義どおりの長さにできた本文だけを出力し、途中までのデータを残さないようにします。
        if (temporaryWriter.GetSize() != PAYLOAD_SIZE)
        {
            return false;
        }

        return _writer.WriteBytes(temporaryWriter.GetBuffer());
    }

    // 固定長の本文からプレイヤー入力を復元します。
    // 長さ・ボタン・各値を検証し、巻き戻し量を復元してYawを正規化した後に出力を更新します。
    bool Read(ByteReader& _reader, PlayerCommand& _command)
    {
        if (_reader.GetRemainingSize() != PAYLOAD_SIZE)
        {
            return false;
        }

        PlayerCommand deserializedCommand;
        std::uint8_t buttons = 0;
        std::uint16_t quantizedViewDelayTicks = 0;

        // 送信と同じ項目順で一時オブジェクトへ読み込み、欠損や未定義のボタンビットを検出します。
        if (!_reader.ReadUInt32(deserializedCommand.m_clientId))
        {
            return false;
        }
        if (!_reader.ReadUInt32(deserializedCommand.m_commandSequence))
        {
            return false;
        }
        if (!_reader.ReadUInt32(deserializedCommand.m_tick))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedCommand.m_moveX))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedCommand.m_moveY))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedCommand.m_moveZ))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedCommand.m_aimYawDegrees))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedCommand.m_aimPitchDegrees))
        {
            return false;
        }
        if (!_reader.ReadUInt8(buttons))
        {
            return false;
        }
        if (!_reader.ReadUInt16(quantizedViewDelayTicks))
        {
            return false;
        }
        if (!_reader.ReadUInt8(deserializedCommand.m_matchInputEpoch))
        {
            return false;
        }

        if (_reader.GetRemainingSize() != 0
            || !IsValidButtons(buttons))
        {
            return false;
        }

        // 1バイトのビット列を各入力へ分解し、整数化された表示遅延を小数Tickへ戻します。
        deserializedCommand.m_jump = (buttons & BUTTON_JUMP) != 0;
        deserializedCommand.m_attack = (buttons & BUTTON_ATTACK) != 0;
        deserializedCommand.m_reload = (buttons & BUTTON_RELOAD) != 0;
        deserializedCommand.m_aim = (buttons & BUTTON_AIM) != 0;
        deserializedCommand.m_crouch = (buttons & BUTTON_CROUCH) != 0;
        deserializedCommand.m_sprint = (buttons & BUTTON_SPRINT) != 0;
        deserializedCommand.m_viewDelayTicks = DequantizeViewDelayTicks(
            quantizedViewDelayTicks);

        if (!IsValidCommand(deserializedCommand))
        {
            return false;
        }

        // 数値検証が通ったYawを共通の角度範囲へ揃え、復元済み入力をまとめて渡します。
        deserializedCommand.m_aimYawDegrees = NormalizeYawDegrees(
            deserializedCommand.m_aimYawDegrees);
        _command = deserializedCommand;
        return true;
    }

    // 直近の入力履歴を件数付きで書き込みます。
    // 件数と通番の順序を確認し、各入力を単体形式で一時バッファにまとめて追加します。
    bool WriteBatch(ByteWriter& _writer, std::span<const PlayerCommand> _commands)
    {
        if (_commands.empty() || _commands.size() > MAX_BATCH_COMMANDS)
        {
            return false;
        }

        ByteWriter temporaryWriter;
        if (!temporaryWriter.WriteUInt8(static_cast<std::uint8_t>(_commands.size())))
        {
            return false;
        }

        // 履歴を入力通番順に書き込み、前の通番が0以外の場合は重複・逆順を拒否します。
        std::uint32_t previousSequence = 0;
        for (const PlayerCommand& command : _commands)
        {
            if ((previousSequence != 0 && command.m_commandSequence <= previousSequence))
            {
                return false;
            }
            if (!Write(temporaryWriter, command))
            {
                return false;
            }
            previousSequence = command.m_commandSequence;
        }
        return _writer.WriteBytes(temporaryWriter.GetBuffer());
    }

    // 件数付きの本文から入力履歴を復元します。
    // 件数と全体長を確認し、入力ごとの復元と通番順の検証が成功した場合だけ出力を更新します。
    bool ReadBatch(
        std::span<const std::uint8_t> _payload,
        std::vector<PlayerCommand>& _commands)
    {
        ByteReader batchReader(_payload);
        std::uint8_t commandCount = 0;
        // 宣言された件数と実際の本文長が一致することを確認してから、各入力の復元へ進みます。
        if (!batchReader.ReadUInt8(commandCount))
        {
            return false;
        }
        if (commandCount == 0 || commandCount > MAX_BATCH_COMMANDS || batchReader.GetRemainingSize()
                != static_cast<std::size_t>(commandCount) * PAYLOAD_SIZE)
        {
            return false;
        }

        // 後続の入力が不正でも元の出力を保持できるよう、復元先を一時的な配列に分けます。
        std::vector<PlayerCommand> restoredCommands;
        restoredCommands.reserve(commandCount);
        std::uint32_t previousSequence = 0;
        for (std::uint8_t index = 0; index < commandCount; ++index)
        {
            std::span<const std::uint8_t> commandPayload;
            if (!batchReader.ReadBytes(commandPayload, PAYLOAD_SIZE))
            {
                return false;
            }
            // 単体のReadは固定長全体を検証するため、バッチ全体ではなく1入力分に範囲を絞ります。
            ByteReader commandReader(commandPayload);
            PlayerCommand command;
            if (!Read(commandReader, command))
            {
                return false;
            }
            if ((previousSequence != 0
                    && command.m_commandSequence <= previousSequence))
            {
                return false;
            }
            previousSequence = command.m_commandSequence;
            restoredCommands.push_back(command);
        }

        _commands = std::move(restoredCommands);
        return true;
    }
}
