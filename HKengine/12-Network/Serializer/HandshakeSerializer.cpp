// 【接続開始時の要求と応答】
// Handshakeはクライアントからの接続要求、HandshakeAckはサーバーが割り当てたID・表示名・Tickの通知です。
// 要求には通信形式の版、要求名、UserId、ゲスト区分、同じ接続試行をまとめるnonceを含めます。
// ここではデータの形式を検証し、版がサーバーと一致するか・人数上限に空きがあるかはSessionManagerが判断します。
// Read系は一時オブジェクトへ復元し、長さ・名前・IDの検証がすべて成功してから出力へ代入します。

#include "HandshakeSerializer.h"

namespace HandshakeSerializer
{
    // クライアントの接続要求を書き込みます。
    // 名前・UserId・nonceを検証し、通信版やゲスト区分とともに一時バッファへまとめて追加します。
    bool Write(
        ByteWriter& _writer,
        const Handshake& _handshake)
    {
        // 検証途中の失敗で呼び出し側のバッファへ不完全な要求を残さないよう、一時領域で組み立てます。
        ByteWriter temporaryWriter;

        if (!UserNamePolicy::ValidateRequestedName(_handshake.m_userName) || !UserIdUtility::IsValid(_handshake.m_userId) || _handshake.m_connectionNonce == 0)
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt16(_handshake.m_protocolVersion))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt8(static_cast<std::uint8_t>(_handshake.m_userName.size())))
        {
            return false;
        }
        if (!temporaryWriter.WriteBytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(_handshake.m_userName.data()),
                _handshake.m_userName.size())))
        {
            return false;
        }
        if (!temporaryWriter.WriteBytes(_handshake.m_userId.m_bytes))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt8(static_cast<std::uint8_t>(_handshake.m_isGuest)))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(static_cast<std::uint32_t>(_handshake.m_connectionNonce >> 32)))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(static_cast<std::uint32_t>(_handshake.m_connectionNonce)))
        {
            return false;
        }

        return _writer.WriteBytes(temporaryWriter.GetBuffer());
    }

    // クライアントの接続要求を読み取ります。
    // 名前・ID・ゲスト区分・nonceと末尾までの消費を検証し、成功時だけ要求を出力します。
    bool Read(
        std::span<const std::uint8_t> _payload,
        Handshake& _handshake)
    {
        if (_payload.size() < HANDSHAKE_MIN_PAYLOAD_SIZE)
        {
            return false;
        }

        ByteReader reader(_payload);
        Handshake restoredHandshake;

        // 名前の長さは文字数ではなくUTF-8のバイト数です。余剰データも拒否して形式の不一致を検出します。
        std::uint8_t userNameSize = 0;
        std::uint8_t isGuest = 0;
        std::uint32_t nonceHigh = 0;
        std::uint32_t nonceLow = 0;
        std::span<const std::uint8_t> userNameBytes;
        if (!reader.ReadUInt16(restoredHandshake.m_protocolVersion))
        {
            return false;
        }
        if (!reader.ReadUInt8(userNameSize))
        {
            return false;
        }
        if (userNameSize > UserNamePolicy::MAX_REQUEST_BYTES)
        {
            return false;
        }
        if (!reader.ReadBytes(userNameBytes, userNameSize))
        {
            return false;
        }
        if (!reader.ReadBytes(restoredHandshake.m_userId.m_bytes))
        {
            return false;
        }
        if (!reader.ReadUInt8(isGuest))
        {
            return false;
        }
        if (isGuest > 1)
        {
            return false;
        }
        if (!reader.ReadUInt32(nonceHigh))
        {
            return false;
        }
        if (!reader.ReadUInt32(nonceLow))
        {
            return false;
        }
        if (reader.GetRemainingSize() != 0)
        {
            return false;
        }

        // 名前のバイト列をstringへコピーします。文字列として許可される内容かは次の名前ポリシーで検証します。
        restoredHandshake.m_userName.assign(
            reinterpret_cast<const char*>(userNameBytes.data()), userNameBytes.size());
        if (!UserNamePolicy::ValidateRequestedName(restoredHandshake.m_userName)
            || !UserIdUtility::IsValid(restoredHandshake.m_userId))
        {
            return false;
        }

        restoredHandshake.m_isGuest = isGuest != 0;
        // 64ビットnonceは上位32ビット、下位32ビットの順で送られるため、同じ順に結合します。
        restoredHandshake.m_connectionNonce = (static_cast<std::uint64_t>(nonceHigh) << 32) | nonceLow;
        if (restoredHandshake.m_connectionNonce == 0)
        {
            return false;
        }

        _handshake = restoredHandshake;
        return true;
    }

    // サーバーの接続応答を書き込みます。
    // 割り当てIDと名前を検証し、サーバーTickと長さ付きの名前を一時バッファにまとめて追加します。
    bool WriteAck(
        ByteWriter& _writer,
        const HandshakeAck& _handshakeAck)
    {
        if ((_handshakeAck.m_assignedClientId < 2 || _handshakeAck.m_snapshotStreamId == 0)
            || !UserNamePolicy::ValidateAssignedName(_handshakeAck.m_assignedUserName))
        {
            return false;
        }

        // 応答全体を一時領域へ組み立て、割り当てID・サーバー時刻・確定した名前をまとめて返します。
        ByteWriter temporaryWriter;

        if (!temporaryWriter.WriteUInt32(_handshakeAck.m_assignedClientId))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(_handshakeAck.m_serverTick))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt8(static_cast<std::uint8_t>(_handshakeAck.m_assignedUserName.size())))
        {
            return false;
        }
        if (!temporaryWriter.WriteBytes(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(_handshakeAck.m_assignedUserName.data()),
                _handshakeAck.m_assignedUserName.size())))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(static_cast<std::uint32_t>(_handshakeAck.m_mapFingerprint >> 32)))
        {
            return false;
        }
        if (!temporaryWriter.WriteUInt32(static_cast<std::uint32_t>(_handshakeAck.m_mapFingerprint)))
        {
            return false;
        }

        // マップ指紋の後に、拡張種別1と今回の接続の差分SnapshotストリームIDを付けます。
        temporaryWriter.WriteUInt8(1);
        temporaryWriter.WriteUInt32(static_cast<std::uint32_t>(_handshakeAck.m_snapshotStreamId >> 32));
        temporaryWriter.WriteUInt32(static_cast<std::uint32_t>(_handshakeAck.m_snapshotStreamId));

        return _writer.WriteBytes(temporaryWriter.GetBuffer());
    }

    // サーバーの接続応答を読み取ります。
    // 割り当てID・Tick・名前を復元し、名前と長さの検証成功時だけ応答を更新します。
    bool ReadAck(
        std::span<const std::uint8_t> _payload,
        HandshakeAck& _handshakeAck)
    {
        if (_payload.size() < HANDSHAKE_ACK_HEADER_SIZE)
        {
            return false;
        }

        ByteReader reader(_payload);
        HandshakeAck restoredAck;

        // 名前のバイト長を読み、上限・本文残量・割り当てIDを確認して不完全な接続応答を除外します。
        std::uint32_t mapHigh = 0;
        std::uint32_t mapLow = 0;
        std::uint8_t assignedUserNameSize = 0;
        std::span<const std::uint8_t> assignedUserNameBytes;
        if (!reader.ReadUInt32(restoredAck.m_assignedClientId))
        {
            return false;
        }
        if (!reader.ReadUInt32(restoredAck.m_serverTick))
        {
            return false;
        }
        if (!reader.ReadUInt8(assignedUserNameSize))
        {
            return false;
        }
        if (assignedUserNameSize > UserNamePolicy::MAX_ASSIGNED_BYTES)
        {
            return false;
        }
        if (!reader.ReadBytes(assignedUserNameBytes, assignedUserNameSize))
        {
            return false;
        }
        if (!reader.ReadUInt32(mapHigh))
        {
            return false;
        }
        if (!reader.ReadUInt32(mapLow))
        {
            return false;
        }
        // 接続をまたいでSnapshotが混ざらないよう、現行形式では非ゼロのストリームIDが必須です。
        std::uint8_t extension = 0;
        std::uint32_t streamHigh = 0, streamLow = 0;
        if (!reader.ReadUInt8(extension) || extension != 1 || !reader.ReadUInt32(streamHigh) || !reader.ReadUInt32(streamLow)) return false;
        restoredAck.m_snapshotStreamId = (static_cast<std::uint64_t>(streamHigh) << 32) | streamLow;
        if (reader.GetRemainingSize() != 0 || restoredAck.m_assignedClientId < 2 || restoredAck.m_snapshotStreamId == 0)
        {
            return false;
        }

        // 受信バッファから名前をコピーし、割り当て名として許可される文字列かを確認します。
        restoredAck.m_assignedUserName.assign(
            reinterpret_cast<const char*>(assignedUserNameBytes.data()), assignedUserNameBytes.size());
        if (!UserNamePolicy::ValidateAssignedName(restoredAck.m_assignedUserName))
        {
            return false;
        }

        // ここまで到達して初めて、呼び出し側が参照する応答内容を確定します。
        restoredAck.m_mapFingerprint = (static_cast<std::uint64_t>(mapHigh) << 32) | mapLow;
        _handshakeAck = restoredAck;
        return true;
    }
}
