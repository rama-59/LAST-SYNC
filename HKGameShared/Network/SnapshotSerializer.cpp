#include "SnapshotSerializer.h"
#include "12-Network/BattleProtocolContract.h"

#include <cmath>
#include <cstddef>
#include <unordered_set>
#include <utility>

#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"

namespace
{
    // Transformの全成分が有限値か確認します。
    // 位置・回転・拡大率の各成分にisfiniteを適用し、NaNや無限大がないか判定します。
    bool IsFiniteTransform(const Transform& _transform)
    {
        return std::isfinite(_transform.m_position.x)
            && std::isfinite(_transform.m_position.y)
            && std::isfinite(_transform.m_position.z)
            && std::isfinite(_transform.m_rotation.x)
            && std::isfinite(_transform.m_rotation.y)
            && std::isfinite(_transform.m_rotation.z)
            && std::isfinite(_transform.m_rotation.w)
            && std::isfinite(_transform.m_scale.x)
            && std::isfinite(_transform.m_scale.y)
            && std::isfinite(_transform.m_scale.z);
    }

    // TransformSnapshotが通信可能か確認します。
    // オブジェクトID、全体Tickとの一致、Transform全成分の有限性を検証します。
    bool IsValidTransformSnapshot(
        const TransformSnapshot& _transformSnapshot,
        std::uint32_t _snapshotTick)
    {
        return IsValidObjectId(_transformSnapshot.m_objectId)
            && _transformSnapshot.m_tick == _snapshotTick
            && IsFiniteTransform(_transformSnapshot.m_transform);
    }

    // プレイヤー状態の通信値と整合性を確認します。
    // ID・各数値・HP・弾数を検証し、生死と復活時間、リロード状態と残り時間の整合性を確認します。
    bool IsValidPlayerStateSnapshot(const PlayerStateSnapshot& _playerState)
    {
        // 数値の範囲と装備状態を先に確認し、受信値がゲーム内で扱える状態かを判定します。
        if (!IsValidClientId(_playerState.m_clientIdValue)
            || !IsValidObjectId(_playerState.m_objectIdValue)
            || !std::isfinite(_playerState.m_position.x)
            || !std::isfinite(_playerState.m_position.y)
            || !std::isfinite(_playerState.m_position.z)
            || !std::isfinite(_playerState.m_aimYawDegrees)
            || !std::isfinite(_playerState.m_aimPitchDegrees)
            || !std::isfinite(_playerState.m_verticalVelocity)
            || _playerState.m_hp > PlayerState::MAX_HP
            || _playerState.m_currentAmmo > AmmoTuning::MAGAZINE_SIZE
            || (!_playerState.m_isReloading
                && _playerState.m_reloadRemainingMilliseconds != 0))
        {
            return false;
        }

        // 生存中はHPが残り、復活待ち時間がないことを要求します。死亡中はHPが0であることを確認します。
        if (_playerState.m_lifeState == PLAYER_LIFE_STATE::ALIVE)
        {
            return _playerState.m_hp > 0
                && _playerState.m_respawnRemainingMilliseconds == 0;
        }

        if (_playerState.m_lifeState == PLAYER_LIFE_STATE::DEAD)
        {
            return _playerState.m_hp == 0;
        }

        return false;
    }

    // WorldSnapshot全体の整合性を確認します。
    // 件数・通信サイズ・試合状態を検証し、各状態の有効性とオブジェクトID・クライアントIDの重複を確認します。
    bool IsValidSnapshot(const WorldSnapshot& _snapshot)
    {
        if (_snapshot.m_transforms.size() > SnapshotSerializer::MAX_TRANSFORM_COUNT
            || _snapshot.m_players.size() > SnapshotSerializer::MAX_PLAYER_STATE_COUNT
            || (_snapshot.m_isMatchEnded && !_snapshot.m_isMatchStarted)
            || (_snapshot.m_isMatchPaused
                && (!_snapshot.m_isMatchStarted || _snapshot.m_isMatchEnded)))
        {
            return false;
        }

        // 配列の件数から通信サイズを計算し、1パケットの上限を超えるSnapshotを拒否します。
        const std::size_t serializedSize = SnapshotSerializer::SNAPSHOT_HEADER_SIZE
            + _snapshot.m_transforms.size() * SnapshotSerializer::TRANSFORM_ENTRY_SIZE
            + _snapshot.m_players.size() * SnapshotSerializer::PLAYER_STATE_ENTRY_SIZE;
        if (serializedSize > PacketHeaderSerializer::MAX_PAYLOAD_SIZE)
        {
            return false;
        }

        // transformsとplayersで同じObjectIdを共有しないようにします。
        // 同一オブジェクトに複数の状態が届くと、適用順序で結果が変わるためです。
        std::unordered_set<ObjectId> objectIds;
        objectIds.reserve(_snapshot.m_transforms.size() + _snapshot.m_players.size());
        for (const TransformSnapshot& transformSnapshot
            : _snapshot.m_transforms)
        {
            if (!IsValidTransformSnapshot(
                transformSnapshot,
                _snapshot.m_tick))
            {
                return false;
            }

            if (!objectIds.insert(transformSnapshot.m_objectId).second)
            {
                return false;
            }
        }

        // プレイヤーはClientIdとObjectIdの両方を一意にし、一般オブジェクトとのID重複も検出します。
        std::unordered_set<ClientId> clientIds;
        clientIds.reserve(_snapshot.m_players.size());
        for (const PlayerStateSnapshot& playerState : _snapshot.m_players)
        {
            if (!IsValidPlayerStateSnapshot(playerState))
            {
                return false;
            }

            if (!clientIds.insert(playerState.m_clientIdValue).second)
            {
                return false;
            }
            if (!objectIds.insert(playerState.m_objectIdValue).second)
            {
                return false;
            }
        }

        return true;
    }

    // オブジェクトのTransform情報を書き込みます。
    // オブジェクトIDに続けて位置・回転・拡大率を書きます。Tickは全体ヘッダーで共有します。
    bool WriteTransformSnapshot(
        ByteWriter& _writer,
        const TransformSnapshot& _transformSnapshot)
    {
        const Transform& transform = _transformSnapshot.m_transform;

        if (!_writer.WriteUInt32(_transformSnapshot.m_objectId))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_position.x))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_position.y))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_position.z))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_rotation.x))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_rotation.y))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_rotation.z))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_rotation.w))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_scale.x))
        {
            return false;
        }
        if (!_writer.WriteFloat(transform.m_scale.y))
        {
            return false;
        }
        return _writer.WriteFloat(transform.m_scale.z);
    }

    // オブジェクトのTransform情報を復元します。
    // IDと各成分を読み、全体のTickを設定して検証し、成功時だけ出力を更新します。
    bool ReadTransformSnapshot(
        ByteReader& _reader,
        std::uint32_t _snapshotTick,
        TransformSnapshot& _transformSnapshot)
    {
        TransformSnapshot deserializedTransform;
        // 個々のTransformのTickは送らず、WorldSnapshot共通のTickから復元します。
        deserializedTransform.m_tick = _snapshotTick;

        Transform& transform = deserializedTransform.m_transform;

        if (!_reader.ReadUInt32(deserializedTransform.m_objectId))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_position.x))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_position.y))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_position.z))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_rotation.x))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_rotation.y))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_rotation.z))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_rotation.w))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_scale.x))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_scale.y))
        {
            return false;
        }
        if (!_reader.ReadFloat(transform.m_scale.z))
        {
            return false;
        }

        if (!IsValidTransformSnapshot(
                deserializedTransform,
                _snapshotTick))
        {
            return false;
        }

        _transformSnapshot = deserializedTransform;
        return true;
    }

    // プレイヤー状態を通信順に書き込みます。
    // ID・位置・照準・HP・弾数・戦績に続け、処理済み入力通番や鉛直速度・接地状態も保存します。
    bool WritePlayerStateSnapshot(
        ByteWriter& _writer,
        const PlayerStateSnapshot& _playerState)
    {
        // 識別・位置・戦闘状態に続けて、入力の処理済み番号と移動再現に必要な状態を送ります。
        if (!_writer.WriteUInt32(_playerState.m_clientIdValue))
        {
            return false;
        }
        if (!_writer.WriteUInt32(_playerState.m_objectIdValue))
        {
            return false;
        }
        if (!_writer.WriteFloat(_playerState.m_position.x))
        {
            return false;
        }
        if (!_writer.WriteFloat(_playerState.m_position.y))
        {
            return false;
        }
        if (!_writer.WriteFloat(_playerState.m_position.z))
        {
            return false;
        }
        if (!_writer.WriteFloat(_playerState.m_aimYawDegrees))
        {
            return false;
        }
        if (!_writer.WriteFloat(_playerState.m_aimPitchDegrees))
        {
            return false;
        }
        if (!_writer.WriteUInt16(_playerState.m_hp))
        {
            return false;
        }
        if (!_writer.WriteUInt8(static_cast<std::uint8_t>(_playerState.m_lifeState)))
        {
            return false;
        }
        if (!_writer.WriteUInt32(_playerState.m_respawnRemainingMilliseconds))
        {
            return false;
        }
        if (!_writer.WriteUInt16(_playerState.m_currentAmmo))
        {
            return false;
        }
        if (!_writer.WriteBool(_playerState.m_isReloading))
        {
            return false;
        }
        if (!_writer.WriteUInt32(_playerState.m_reloadRemainingMilliseconds))
        {
            return false;
        }
        if (!_writer.WriteBool(_playerState.m_isAiming))
        {
            return false;
        }
        if (!_writer.WriteUInt16(_playerState.m_killCount))
        {
            return false;
        }
        if (!_writer.WriteUInt16(_playerState.m_deathCount))
        {
            return false;
        }
        if (!_writer.WriteBool(_playerState.m_isMatchWinner))
        {
            return false;
        }
        if (!_writer.WriteUInt32(_playerState.m_lastProcessedCommandSequence))
        {
            return false;
        }
        if (!_writer.WriteFloat(_playerState.m_verticalVelocity))
        {
            return false;
        }
        // 既存の接地バイトに姿勢をまとめ、分割単位の57バイトを維持します。
        if (_playerState.m_crouchStep > BattleProtocolContract::CrouchTicks) return false;
        if (_playerState.m_isCrouching && _playerState.m_isSprinting) return false;
        return _writer.WriteUInt8(static_cast<std::uint8_t>((_playerState.m_isGrounded ? 1 : 0)
            | (_playerState.m_isCrouching ? 2 : 0) | (_playerState.m_isSprinting ? 4 : 0) | (_playerState.m_crouchStep << 3)));
    }

    // 通信本文からプレイヤー状態を復元します。
    // 送信時と同じ順に各項目を読み、生死などの状態の整合性を検証して出力を更新します。
    bool ReadPlayerStateSnapshot(
        ByteReader& _reader,
        PlayerStateSnapshot& _playerState)
    {
        PlayerStateSnapshot deserializedPlayerState;
        std::uint8_t lifeStateValue = 0;
        if (!_reader.ReadUInt32(deserializedPlayerState.m_clientIdValue))
        {
            return false;
        }
        if (!_reader.ReadUInt32(deserializedPlayerState.m_objectIdValue))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedPlayerState.m_position.x))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedPlayerState.m_position.y))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedPlayerState.m_position.z))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedPlayerState.m_aimYawDegrees))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedPlayerState.m_aimPitchDegrees))
        {
            return false;
        }
        if (!_reader.ReadUInt16(deserializedPlayerState.m_hp))
        {
            return false;
        }
        if (!_reader.ReadUInt8(lifeStateValue))
        {
            return false;
        }
        if (!_reader.ReadUInt32(deserializedPlayerState.m_respawnRemainingMilliseconds))
        {
            return false;
        }
        if (!_reader.ReadUInt16(deserializedPlayerState.m_currentAmmo))
        {
            return false;
        }
        if (!_reader.ReadBool(deserializedPlayerState.m_isReloading))
        {
            return false;
        }
        if (!_reader.ReadUInt32(deserializedPlayerState.m_reloadRemainingMilliseconds))
        {
            return false;
        }
        if (!_reader.ReadBool(deserializedPlayerState.m_isAiming))
        {
            return false;
        }
        if (!_reader.ReadUInt16(deserializedPlayerState.m_killCount))
        {
            return false;
        }
        if (!_reader.ReadUInt16(deserializedPlayerState.m_deathCount))
        {
            return false;
        }
        if (!_reader.ReadBool(deserializedPlayerState.m_isMatchWinner))
        {
            return false;
        }
        if (!_reader.ReadUInt32(deserializedPlayerState.m_lastProcessedCommandSequence))
        {
            return false;
        }
        if (!_reader.ReadFloat(deserializedPlayerState.m_verticalVelocity))
        {
            return false;
        }
        std::uint8_t movement = 0;
        if (!_reader.ReadUInt8(movement) || (movement & 7) >= 6 || (movement >> 3) > BattleProtocolContract::CrouchTicks) return false;
        deserializedPlayerState.m_crouchStep = movement >> 3;
        deserializedPlayerState.m_isGrounded = (movement & 1) != 0;
        deserializedPlayerState.m_isCrouching = (movement & 2) != 0;
        deserializedPlayerState.m_isSprinting = (movement & 4) != 0;

        // 列挙型へ戻した後にHPや復活時間との整合性を確認し、未定義の生死状態も拒否します。
        deserializedPlayerState.m_lifeState = static_cast<PLAYER_LIFE_STATE>(lifeStateValue);
        if (!IsValidPlayerStateSnapshot(deserializedPlayerState))
        {
            return false;
        }

        _playerState = deserializedPlayerState;
        return true;
    }
}

namespace SnapshotSerializer
{
    // WorldSnapshot全体を書き込みます。
    // 全体を検証し、試合情報・件数・Transform・プレイヤー状態を一時領域に書いてサイズ確認後に追加します。
    bool Write(ByteWriter& _writer, const WorldSnapshot& _snapshot)
    {
        if (!IsValidSnapshot(_snapshot))
        {
            return false;
        }

        ByteWriter temporaryWriter;

        const std::uint16_t transformCount =
            static_cast<std::uint16_t>(_snapshot.m_transforms.size());
        const std::uint8_t playerStateCount =
            static_cast<std::uint8_t>(_snapshot.m_players.size());

        // 共通の時刻・試合状態・配列件数を先頭へ書き、後続データの読み方を確定します。
        if (!temporaryWriter.WriteUInt32(_snapshot.m_tick))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(_snapshot.m_matchRemainingMilliseconds))
        {
            return false;
        }
        if (!temporaryWriter.WriteBool(_snapshot.m_isMatchStarted))
        {
            return false;
        }
        if (!temporaryWriter.WriteBool(_snapshot.m_isMatchEnded))
        {
            return false;
        }
        if (!temporaryWriter.WriteBool(_snapshot.m_isMatchPaused))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt8(_snapshot.m_matchInputEpoch))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt16(transformCount))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt8(playerStateCount))
        {
            return false;
        }

        // 一般オブジェクトのTransformを先に並べ、その後へプレイヤー専用の状態を続けます。
        for (const TransformSnapshot& transformSnapshot
            : _snapshot.m_transforms)
        {
            if (!WriteTransformSnapshot(
                temporaryWriter,
                transformSnapshot))
            {
                return false;
            }
        }

        for (const PlayerStateSnapshot& playerState : _snapshot.m_players)
        {
            if (!WritePlayerStateSnapshot(temporaryWriter, playerState))
            {
                return false;
            }
        }

        const std::size_t expectedSize =
            SNAPSHOT_HEADER_SIZE
            + TRANSFORM_ENTRY_SIZE
            * static_cast<std::size_t>(transformCount)
            + PLAYER_STATE_ENTRY_SIZE
            * static_cast<std::size_t>(playerStateCount);

        // 全項目を書いたサイズを形式定義と照合し、完全な本文だけを呼び出し側へ追加します。
        if (temporaryWriter.GetSize() != expectedSize)
        {
            return false;
        }

        return _writer.WriteBytes(temporaryWriter.GetBuffer());
    }

    // 通信本文からWorldSnapshot全体を復元します。
    // 件数から本文長を検証して各状態を読み、ID重複や試合状態の検証成功時だけ出力を更新します。
    bool Read(ByteReader& _reader, WorldSnapshot& _snapshot)
    {
        const std::size_t payloadSize = _reader.GetRemainingSize();

        if (payloadSize < SNAPSHOT_HEADER_SIZE
            || payloadSize
        > PacketHeaderSerializer::MAX_PAYLOAD_SIZE)
        {
            return false;
        }

        WorldSnapshot deserializedSnapshot;
        std::uint16_t transformCount = 0;
        std::uint8_t playerStateCount = 0;

        // 配列を読む前に共通ヘッダーを復元し、後続の要素数とSnapshotの時刻を取り出します。
        if (!_reader.ReadUInt32(deserializedSnapshot.m_tick))
        {
            return false;
        }
        if (!_reader.ReadUInt32(deserializedSnapshot.m_matchRemainingMilliseconds))
        {
            return false;
        }
        if (!_reader.ReadBool(deserializedSnapshot.m_isMatchStarted))
        {
            return false;
        }
        if (!_reader.ReadBool(deserializedSnapshot.m_isMatchEnded))
        {
            return false;
        }
        if (!_reader.ReadBool(deserializedSnapshot.m_isMatchPaused))
        {
            return false;
        }
        if (!_reader.ReadUInt8(deserializedSnapshot.m_matchInputEpoch))
        {
            return false;
        }
        if (!_reader.ReadUInt16(transformCount))
        {
            return false;
        }
        if (!_reader.ReadUInt8(playerStateCount))
        {
            return false;
        }

        if (transformCount > MAX_TRANSFORM_COUNT
            || playerStateCount > MAX_PLAYER_STATE_COUNT)
        {
            return false;
        }

        const std::size_t expectedSize =
            SNAPSHOT_HEADER_SIZE
            + TRANSFORM_ENTRY_SIZE
            * static_cast<std::size_t>(transformCount)
            + PLAYER_STATE_ENTRY_SIZE
            * static_cast<std::size_t>(playerStateCount);

        // 件数から必要サイズを再計算し、配列確保の前に欠損・余分な末尾データを拒否します。
        if (payloadSize != expectedSize)
        {
            return false;
        }

        // 一般オブジェクトを共通Tick付きで復元します。途中で失敗しても呼び出し側のSnapshotは保持します。
        deserializedSnapshot.m_transforms.reserve(transformCount);

        for (std::uint16_t index = 0;
            index < transformCount;
            ++index)
        {
            TransformSnapshot transformSnapshot;

            if (!ReadTransformSnapshot(
                _reader,
                deserializedSnapshot.m_tick,
                transformSnapshot))
            {
                return false;
            }

            deserializedSnapshot.m_transforms.push_back(
                transformSnapshot);
        }

        // プレイヤーごとのHP・弾数・移動状態を復元し、単体の状態検証を済ませてから追加します。
        deserializedSnapshot.m_players.reserve(playerStateCount);
        for (std::uint8_t index = 0; index < playerStateCount; ++index)
        {
            PlayerStateSnapshot playerState;
            if (!ReadPlayerStateSnapshot(_reader, playerState))
            {
                return false;
            }

            deserializedSnapshot.m_players.push_back(playerState);
        }

        if (_reader.GetRemainingSize() != 0
            || !IsValidSnapshot(deserializedSnapshot))
        {
            return false;
        }

        // サイズだけでなくIDの重複や状態の整合性も検証できた時点で、出力をまとめて置き換えます。
        _snapshot = std::move(deserializedSnapshot);
        return true;
    }
}
