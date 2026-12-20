#include "ClientRuntime.h"
#include <conio.h>
#include "11-Component/01-Collider/02-Cube/CubeCollider3DComponent.h"
#include "ClientRuntimeConstants.h"
#include <algorithm>
#include <format>
#include <iostream>
#include <imgui.h>
#include "02-Debug/Logger.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/MatchTuning.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "HKClientRuntime/Presentation/Player/Rendering/PlayerRendererComponent.h"
#include "12-Network/NetworkProtocol.h"
#include "12-Network/Serializer/ByteReader.h"
#include "12-Network/Serializer/ByteWriter.h"
#include "HKGameShared/Network/ChatSerializer.h"
#include "HKGameShared/Network/CombatEventSerializer.h"
#include "12-Network/Serializer/ConnectionControlSerializer.h"
#include "HKGameShared/Network/PlayerCommandSerializer.h"

// 通信の送受信とサーバー確定状態の反映。
using ClientRuntimeConstants::LOCAL_PREDICTION_CLIENT_ID;

namespace
{
    constexpr std::size_t INPUT_REDUNDANCY_COUNT = 3; //!< 1入力を現在と後続2パケットへ含めます。

}

/**
 * @brief Transportの異常イベントをRuntimeの切断処理へ反映します。
 * @details 確定した経路を表示用に保存し、サーバー向けReliable履歴が溢れた場合は切断して同期オブジェクトを消します。
 */
void ClientRuntime::HandleTransportEvents()
{
    if (!m_transport || !m_connection.has_value())
    {
        return;
    }

    // 採用されたIP経路を表示へ反映し、Reliable履歴の上限超過は接続継続が困難な状態として切断へ移します。
    NetworkTransportEvent event;
    while (m_transport->PollEvent(event))
    {
        if (event.m_type == NETWORK_TRANSPORT_EVENT_TYPE::ENDPOINT_CONFIRMED
            && event.m_clientIdValue == NetworkProtocol::SERVER_CLIENT_ID)
        {
            m_confirmedEndpointLabel = FormatEndpoint(event.m_endpoint);
            if (event.m_endpoint.m_ipAddress.find(':') != std::string::npos)
            {
                m_confirmedEndpointLabel += " (IPv6)";
            }
            else
            {
                m_confirmedEndpointLabel += " (IPv4)";
            }
            Logger::Info("[ClientRuntime] Endpoint confirmed: " + m_confirmedEndpointLabel);
            continue;
        }
        if (event.m_type != NETWORK_TRANSPORT_EVENT_TYPE::RELIABLE_BACKLOG_OVERFLOW
            || event.m_clientIdValue != NetworkProtocol::SERVER_CLIENT_ID)
        {
            continue;
        }

        Logger::Error("[ClientRuntime] Reliable backlog overflow. Disconnecting.");
        m_connection->Disconnect(DISCONNECT_REASON::PROTOCOL_ERROR, false);
        if (!HasRetainedMatchResults())
        {
            // 受信済みの確定結果は通信障害で消さず、明示退出時に破棄します。
            ClearDisconnectedWorld();
        }
    }
}

/**
 * @brief 終了通知の未ACKを受信または期限まで再送処理します。
 * @details 最大300msまで受信と再送更新を繰り返し、残ったACK待ち件数があれば警告を記録します。
 */
void ClientRuntime::DrainReliable()
{
    if (!m_transport)
    {
        return;
    }

    // ゲーム通知の処理は止めつつTransportのACK受信と再送を進め、終了が無期限に止まらないよう300msで打ち切ります。
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds{ 300 };
    while (m_transport->GetPendingReliableCount(NetworkProtocol::SERVER_CLIENT_ID) > 0
        && std::chrono::steady_clock::now() < deadline)
    {
        m_transport->PollReceive(
            [](ClientId, const NetworkEndpoint&, PACKET_TYPE, std::span<const std::uint8_t>) {});
        m_transport->Update(std::chrono::milliseconds{ 1 });
        std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
    }

    const std::size_t pendingCount =
        m_transport->GetPendingReliableCount(NetworkProtocol::SERVER_CLIENT_ID);
    if (pendingCount != 0)
    {
        Logger::Warning(
            "[Network] Client reliable drain timed out. Pending = "
            + std::to_string(pendingCount));
    }
}

/**
 * @brief ネットワークパケットを受信して接続処理へ振り分けます。
 * @details 受信種別に応じて接続・Snapshot・戦闘イベント・設定を検証して反映し、Transportイベントも処理します。
 */
void ClientRuntime::PollNetwork()
{
    if (!m_transport || !m_connection.has_value())
    {
        return;
    }

    m_transport->PollReceive(
        [this](
            ClientId _source,
            const NetworkEndpoint& _remoteEndpoint,
            PACKET_TYPE _packetType,
            std::span<const std::uint8_t> _payload)
        {
            (void)_remoteEndpoint;
            HandleServerPacket(_source, _packetType, _payload);
        });

    // 定義や表示名がHandshakeAckより先に届くと、接続の確定前なので破棄される。
    // 確定後に不足を再要求する。待っている間に要求が連発しないよう、1秒以上間隔を空ける。
    const auto now = std::chrono::steady_clock::now();
    if (m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED
        && deltaReceiver.NeedsDefinitions() && now - lastDefinitionRequest >= std::chrono::seconds{1})
    {
        const std::array<std::uint8_t, 1> request{1};
        m_transport->Send(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::SNAPSHOT_BASELINE_REQUEST, DELIVERY_MODE::UNRELIABLE, request);
        deltaReceiver.DefinitionRequestSent();
        lastDefinitionRequest = now;
    }
    // 名前の追加配信を理解する接続だけが要求します。旧サーバーへの再試行は5回で止めます。
    if (m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED && m_identityRequestCount < 5
        && deltaReceiver.GetPlayerDisplayName(m_connection->GetClientId()).empty()
        && now - m_lastIdentityRequest >= std::chrono::seconds{1})
    {
        const auto stream = m_connection->GetSnapshotStreamId();
        ByteWriter request;
        request.WriteUInt8(1);
        request.WriteUInt32(static_cast<std::uint32_t>(stream >> 32));
        request.WriteUInt32(static_cast<std::uint32_t>(stream));
        m_transport->Send(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::PLAYER_IDENTITY,
            DELIVERY_MODE::UNRELIABLE, request.GetBuffer());
        ++m_identityRequestCount;
        m_lastIdentityRequest = now;
    }
    // 同じフレームで届いた差分ページや戦績を反映した後、表示用の状態をまとめて取り出す。
    WorldSnapshot snapshot;
    if (deltaReceiver.TakeSnapshot(snapshot, playerScores))
    {
        (void)ApplySnapshot(snapshot);
        snapshotInterest.radius = 60.0f;
        snapshotInterest.hysteresis = 10.0f;
        if (m_localPlayerSnapshot) snapshotInterest.center = m_localPlayerSnapshot->m_position;
    }
    HandleTransportEvents();
}

// 送信元と接続状態を検証し、サーバー通知を対応する表示・複製状態へ反映します。
void ClientRuntime::HandleServerPacket(ClientId _source, PACKET_TYPE _packetType, std::span<const std::uint8_t> _payload)
{
    if (_packetType == PACKET_TYPE::PING)
    {
        // 接続前の測定要求もConnectionへ渡し、送信元・接続状態・本文長を確認する。
        m_connection->HandlePacket(_source, _packetType, _payload);
        return;
    }
    // 接続前は固定形式の拒否も処理し、理由を保存してからロビーへ戻す。
    if (_packetType == PACKET_TYPE::REJECT)
    {
        m_connection->HandlePacket(_source, _packetType, _payload);
        return;
    }
    if (_packetType != PACKET_TYPE::HANDSHAKE_ACK)
    {
        if (m_connection->GetState() != CLIENT_CONNECTION_STATE::CONNECTED)
        {
            return;
        }
    }

    switch (_packetType)
    {
    case PACKET_TYPE::HANDSHAKE_ACK:
        if (!m_connection->HandlePacket(_source, _packetType, _payload))
        {
            return;
        }
        if (m_isRejoining && m_connection->GetClientId() != m_matchRejoin.GetClientId())
        {
            // 元の参加者と一致するまで入力送信やSnapshot同期を始めない。
            m_connection->Disconnect(DISCONNECT_REASON::PROTOCOL_ERROR, true);
            m_matchRejoin.Forget();
            m_frontendStatus = "前の試合のプレイヤーIDが一致しません。";
            return;
        }
        if (m_isRejoining && m_connection->GetSnapshotStreamId() == m_matchRejoin.GetStreamId())
        {
            // UDPポートが再利用されて旧接続が応答した場合は、その接続の失効を待ってやり直す。
            m_connection->Disconnect(DISCONNECT_REASON::TIMEOUT, false);
            m_nextRejoinAttempt = std::chrono::steady_clock::now() + NetworkProtocol::CONNECTION_TIMEOUT;
            return;
        }

        // 今回割り当てられたストリームIDに差分履歴を紐付け、以前の接続の状態を初期化する。
        deltaReceiver.Reset(m_connection->GetSnapshotStreamId(), m_connection->GetClientId());
        // 接続ごとに一度だけ要求する。旧サーバーでは従来の定義と通常の同期を使う。
        {
            ByteWriter request;
            DeltaSnapshotStream::WriteCurrentAnchorRequest(request, deltaReceiver.Stream());
            m_transport->Send(NetworkProtocol::SERVER_CLIENT_ID, PACKET_TYPE::ENTITY_DEFINITIONS,
                DELIVERY_MODE::RELIABLE, request.GetBuffer());
        }
        lastDefinitionRequest = {};
        m_identityRequestCount = 0;
        m_lastIdentityRequest = {};
        m_matchStatus = {};
        m_isBattleRoyaleMapOpen = false;
        Logger::Info(
            "[ClientRuntime] Connected. ClientId = "
            + std::to_string(m_connection->GetClientId())
            + ", ServerTick = "
            + std::to_string(m_connection->GetServerTick()));
        return;
    // 各通知は送信元と本文を検証してから扱い、有効な受信だけで無通信タイマーを更新します。
    case PACKET_TYPE::CHAT:
    {
        ChatMessage message;

        if (_source != NetworkProtocol::SERVER_CLIENT_ID)
        {
            return;
        }
        if (ChatSerializer::Read(_payload, message))
        {
            m_connection->NotifyValidServerPacket();
            Logger::Info(
                "[Chat] <"
                + std::to_string(message.m_senderId)
                + ">: "
                + message.m_text);
        }
        return;
    }
    case PACKET_TYPE::ENTITY_DEFINITIONS:
        if (_source == NetworkProtocol::SERVER_CLIENT_ID && deltaReceiver.Definitions(_payload)) m_connection->NotifyValidServerPacket();
        return;
    case PACKET_TYPE::PLAYER_METADATA:
        if (_source == NetworkProtocol::SERVER_CLIENT_ID && deltaReceiver.MetadataPacket(_payload)) m_connection->NotifyValidServerPacket();
        return;
    case PACKET_TYPE::PLAYER_IDENTITY:
        if (_source == NetworkProtocol::SERVER_CLIENT_ID && deltaReceiver.IdentitiesPacket(_payload)) m_connection->NotifyValidServerPacket();
        return;
    case PACKET_TYPE::QUANTIZED_SNAPSHOT:
        if (_source == NetworkProtocol::SERVER_CLIENT_ID && deltaReceiver.Snapshot(_payload)) m_connection->NotifyValidServerPacket();
        return;
    case PACKET_TYPE::COMBAT_EVENTS:
    case PACKET_TYPE::SNAPSHOT_EVENTS:
    {
        if (_source != NetworkProtocol::SERVER_CLIENT_ID) return;
        std::vector<DeltaSnapshotStream::Event> events;
        std::uint32_t tick = 0;
        if (_packetType == PACKET_TYPE::SNAPSHOT_EVENTS)
        {
            // 同梱されたSnapshotを復元できたときだけ、そのパケット内の戦闘通知を展開する。
            DeltaSnapshotStream::Page page;
            if (!DeltaSnapshotStream::SplitEvents(_payload, page, events)) return;
            if (!deltaReceiver.Snapshot(page)) return;
        }
        else if (!DeltaSnapshotStream::ReadEvents(_payload, tick, events)) return;
        for (const auto& event : events) HandleServerPacket(_source, event.type, event.payload);
        m_connection->NotifyValidServerPacket();
        return;
    }
    // 確定した終点を射線描画へ渡す。他者の発砲動作は表示用のTickに合わせて別途再生する。
    case PACKET_TYPE::QUANTIZED_SHOT_TRACE:
    {
        if (_source != NetworkProtocol::SERVER_CLIENT_ID)
        {
            return;
        }
        ShotTraceMessage message;
        if (!deltaReceiver.Trace(_payload, message))
        {
            return;
        }
        m_connection->NotifyValidServerPacket();
        if (!m_isHeadless) { m_shotTraceEffects.Add(message); }
        if (message.m_shooterClientId != m_connection->GetClientId())
        {
            m_playerActionQueue.Enqueue(PlayerActionEvent{
                message.m_shooterClientId, message.m_fireTick, PLAYER_ACTION_TYPE::FIRE});
            m_clientAudio.PlayAt(GAME_SOUND::FIRE, message.m_origin, 0.9f, 0.06f);
        }
        if (message.m_kind != SHOT_HIT_KIND::MISS)
        {
            GAME_SOUND sound = GAME_SOUND::IMPACT_WALL;
            if (message.m_kind == SHOT_HIT_KIND::PLAYER)
            {
                sound = GAME_SOUND::IMPACT_PLAYER;
            }
            m_clientAudio.PlayAt(sound, message.m_endpoint, 0.8f);
        }
        return;
    }
    case PACKET_TYPE::DAMAGE_APPLIED:
    {
        DamageAppliedMessage message;
        if (_source != NetworkProtocol::SERVER_CLIENT_ID)
        {
            return;
        }
        if (CombatEventSerializer::Read(_payload, message))
        {
            m_connection->NotifyValidServerPacket();
            // この通知は被弾・命中演出に使う。自分のHPの確定値はSnapshotで受け取る。
            // 自分と他者で表示時刻が異なるため、被弾動作の再生待ちを分ける。
            const PlayerActionEvent action{
                message.m_victimClientId,
                message.m_serverTick,
                PLAYER_ACTION_TYPE::HIT};
            if (message.m_victimClientId == m_connection->GetClientId())
            {
                m_localActionQueue.Enqueue(action);
                m_clientAudio.Play(GAME_SOUND::HURT, 0.9f, 0.05f);
                // 攻撃者が切断・未受信で位置が取れない場合は方向を出しません。
                const GameObject* attacker = FindPlayerObject(message.m_attackerClientId);
                const GameObject* localPlayer = m_world.FindObject(m_localPlayerObjectId);
                if (attacker != nullptr && localPlayer != nullptr)
                {
                    m_hudSystem.GetFeedback().NotifyDamageTaken(
                        message.m_attackerClientId,
                        ComputeDamageIndicatorAngle(
                            localPlayer->GetRenderTransform().m_position,
                            m_renderSystem.GetCamera().GetYawDegrees(),
                            attacker->GetRenderTransform().m_position));
                }
            }
            else
            {
                m_playerActionQueue.Enqueue(action);
            }
            // サーバーがダメージを認めたときだけ届くため、同士討ち無効などで嘘の命中音は出ません。
            if (message.m_attackerClientId == m_connection->GetClientId())
            {
                m_clientAudio.Play(GAME_SOUND::HIT_CONFIRM, 0.8f, 0.03f);
                m_hudSystem.GetFeedback().NotifyHitConfirmed(message.m_victimClientId, message.m_damage);
            }
        }
        return;
    }
    case PACKET_TYPE::PLAYER_KILLED:
    {
        PlayerKilledMessage message;
        if (_source != NetworkProtocol::SERVER_CLIENT_ID)
        {
            return;
        }
        if (CombatEventSerializer::Read(_payload, message))
        {
            m_connection->NotifyValidServerPacket();
            HandlePlayerKilled(message);
        }
        return;
    }
    case PACKET_TYPE::MATCH_STATUS:
    {
        MatchStatus status;
        if (_source != NetworkProtocol::SERVER_CLIENT_ID || !MatchStatus::Read(_payload, status) ||
            status.streamId != m_connection->GetSnapshotStreamId()) return;
        if (m_matchStatus.mode != 0 && static_cast<std::int32_t>(status.tick - m_matchStatus.tick) <= 0) return;
        if (status.spectatorTarget == m_connection->GetClientId() ||
            (status.mode != 5 && status.GetTeam(m_connection->GetClientId()) != status.ownTeam)) return;
        m_matchStatus = status;
        m_connection->NotifyValidServerPacket();
        return;
    }
    case PACKET_TYPE::RUNTIME_NETWORK_SETTINGS:
    {
        RuntimeNetworkSettingsMessage message;
        if (_source != NetworkProtocol::SERVER_CLIENT_ID)
        {
            return;
        }
        if (ConnectionControlSerializer::ReadRuntimeNetworkSettings(
                _payload,
                message))
        {
            m_connection->NotifyValidServerPacket();
            // 同じ設定通知の再受信では補間設定を再適用せず、Revisionが変わったときだけ受信統計と表示設定を更新します。
            if (message.m_revision != m_lastRuntimeSettingsRevision)
            {
                m_connection->SetSnapshotIntervalTicks(
                    message.m_snapshotIntervalTicks);
                m_snapshotApplier.SetRemoteInterpolationSettings(
                    message.m_remoteInterpolationDelayMilliseconds,
                    message.m_remoteCorrectionSpeed);
                m_lastRuntimeSettingsRevision = message.m_revision;
            }

        }
        return;
    }
    case PACKET_TYPE::PONG:
        (void)m_connection->HandlePong(_source, _payload);
        return;
    case PACKET_TYPE::DISCONNECT:
        if (m_connection->HandleDisconnect(_source, _payload))
        {
            if (!HasRetainedMatchResults())
            {
                // 結果配信後の正常RESETでは、最終順位を表示するワールドを保持します。
                ClearDisconnectedWorld();
            }
        }
        return;
    default:
        return;
    }
}

/**
 * @brief クライアント接続状態とHandshake再送時間を更新します。
 * @details 経過時間を接続管理へ渡してタイムアウトや切断を処理し、ウィンドウ未使用時はチャット入力も取り込みます。
 * @param[in] _deltaTime 前回フレームからの経過時間です。
 */
void ClientRuntime::UpdateNetwork(float _deltaTime)
{
    if (!m_connection.has_value())
    {
        return;
    }

    // 更新前の接続状態を残し、タイムアウトなどで今回切断へ変わったことを検出できるようにします。
    const CLIENT_CONNECTION_STATE previousState = m_connection->GetState();
    const auto elapsedTime = std::chrono::duration_cast<NetworkProtocol::ConnectionDuration>(
        std::chrono::duration<float>{ _deltaTime });
    m_connection->Update(elapsedTime);
    if (m_isFrontendEnabled)
    {
        if (previousState == CLIENT_CONNECTION_STATE::CONNECTING)
        {
            if (m_connection->GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED)
            {
                HandleHandshakeFailure();
            }
        }
    }
    // 接続が途切れた瞬間に同期オブジェクトと予測を消し、以前のサーバー状態を表示し続けないようにします。
    if (previousState == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        if (m_connection->GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED)
        {
            if (!HasRetainedMatchResults())
            {
                // 予測と表示を消してから、最後の切断理由で再接続の可否を判断する。
                ClearDisconnectedWorld();
                if (m_isFrontendEnabled)
                {
                    HandleBattleDisconnect();
                }
            }
        }
    }

    // 描画ウィンドウがある場合、移動キーがチャット文字として入力されるのを防ぐため、
    // コンソール入力は使いません。入力はすべてウィンドウ側で取得します。
    if (m_windowSystem.IsInitialized())
    {
        return;
    }

    // コンソール実行時は矢印を移動、Enterをチャット送信、Backspaceを文字削除として処理します。
    while (_kbhit() != 0)
    {
        const int character = _getch();

        if (character == 0 || character == 224)
        {
            if (_kbhit() != 0)
            {
                ApplyArrowKeyInput(_getch());
            }
            continue;
        }

        if (character == '\r')
        {
            (void)SendChat();
            m_inputBuffer.clear();
            std::cout << '\n';
            continue;
        }

        if (character == '\b')
        {
            if (!m_inputBuffer.empty())
            {
                m_inputBuffer.pop_back();
                std::cout << "\b \b" << std::flush;
            }
            continue;
        }

        if (character >= 32 && character <= 126
            && m_inputBuffer.size() < ChatSerializer::MAX_CHAT_TEXT_LENGTH)
        {
            m_inputBuffer.push_back(static_cast<char>(character));
            std::cout.put(static_cast<char>(character));
            std::cout.flush();
        }
    }
}

// 入力中のチャットをサーバーへ送る関数
// 接続済みかつ空でない入力をClientId付きで直列化し、Reliableで送信します。
bool ClientRuntime::SendChat()
{
    if (!m_transport
        || !m_connection.has_value()
        || m_connection->GetState() != CLIENT_CONNECTION_STATE::CONNECTED
        || m_inputBuffer.empty())
    {
        return false;
    }

    ByteWriter writer;
    const ChatMessage message{
        m_connection->GetClientId(),
        m_inputBuffer
    };

    if (!ChatSerializer::Write(writer, message))
    {
        return false;
    }

    m_transport->Send(
        NetworkProtocol::SERVER_CLIENT_ID,
        PACKET_TYPE::CHAT,
        DELIVERY_MODE::RELIABLE,
        writer.GetBuffer());

    return true;
}

/**
 * @brief 現在の固定Tickに対応するPlayerCommandをサーバーへ送信します。
 * @details 現在入力へ通番・推定サーバーTick・表示遅延を付け、直近2入力までを同梱してUnreliableで送ります。
 * @return 送信したPlayerCommandを返します。送信できない場合はstd::nulloptです。
 */
std::optional<PlayerCommand> ClientRuntime::SendPlayerCommand(bool _isCrouching)
{
    if (!m_transport
        || !m_connection.has_value()
        || m_connection->GetState() != CLIENT_CONNECTION_STATE::CONNECTED
        || m_inputMode != CLIENT_INPUT_MODE::GAMEPLAY)
    {
        return std::nullopt;
    }

    // 現在の操作へ新しい通番と推定サーバーTickを付け、サーバーが重複除外と処理時刻の照合に使えるようにします。
    const std::uint32_t commandSequence = m_commandSequence + 1;
    PlayerCommand command{
        m_connection->GetClientId(),
        commandSequence,
        m_connection->GetEstimatedServerTick(),
        m_moveX,
        0.0f,
        m_moveZ,
        m_renderSystem.GetCamera().GetYawDegrees(),
        m_renderSystem.GetCamera().GetPitchDegrees(),
        m_isJumpRequested,
        m_isAttackRequested,
        m_isReloadRequested,
        m_isAimHeld
    };
    command.m_crouch = _isCrouching;
    // 射撃を優先し、サーバーと予測の両方に同じ歩行入力を渡します。
    command.m_sprint = m_isSprintHeld && !command.m_attack;
    if (m_localPlayerSnapshot)
    {
        command.ResolveAim(m_localPlayerSnapshot->m_isReloading, m_localPlayerSnapshot->m_currentAmmo,
            m_isMatchStarted && !m_isMatchEnded);
    }
    // 試合の入力世代と、自分が見ている表示Tickの遅れを添えて、古い入力の除外と命中時の巻き戻しに使います。
    command.m_matchInputEpoch = m_matchInputEpoch;
    const double estimatedTick = static_cast<double>(
        m_connection->GetEstimatedServerTick());
    const double playbackTick = m_snapshotApplier.GetPlaybackTick();
    command.m_viewDelayTicks = 0.0f;
    if (playbackTick > 0.0f)
    {
        // 絶対Tick同士をdoubleで減算し、小さな時間差にしてから通信形式のfloatへ変換します。
        command.m_viewDelayTicks = static_cast<float>((std::max)(estimatedTick - playbackTick, 0.0));
    }
    // 直近の入力も同梱し、1パケット失われても次の受信で単発操作を復元できるようにします。
    std::vector<PlayerCommand> commandBatch;
    commandBatch.reserve(INPUT_REDUNDANCY_COUNT);
    const std::size_t historyCount = (std::min)(
        m_recentCommands.size(),
        INPUT_REDUNDANCY_COUNT - 1);
    const auto historyBegin = m_recentCommands.end()
        - static_cast<std::ptrdiff_t>(historyCount);
    commandBatch.insert(commandBatch.end(), historyBegin, m_recentCommands.end());
    commandBatch.push_back(command);

    ByteWriter writer;
    if (!PlayerCommandSerializer::WriteBatch(writer, commandBatch))
    {
        return std::nullopt;
    }

    // 復元済みのページ番号を入力に載せ、サーバーが次の送信で差分の基準にできるようにする。
    deltaReceiver.AppendAck(writer);
    m_transport->Send(
        NetworkProtocol::SERVER_CLIENT_ID,
        PACKET_TYPE::PLAYER_COMMAND,
        DELIVERY_MODE::UNRELIABLE,
        writer.GetBuffer());
    // 直列化して送信処理へ渡せた入力だけ通番を確定し、次回の同梱用に件数上限付きで保存します。
    m_commandSequence = commandSequence;
    m_recentCommands.push_back(command);
    while (m_recentCommands.size() > INPUT_REDUNDANCY_COUNT)
    {
        m_recentCommands.pop_front();
    }
    // 入力のリセットはRunFixedSimulation側で接続の有無に関わらず統一して行う。

    return command;
}

bool ClientRuntime::ApplySnapshot(const WorldSnapshot& _snapshot)
{
    const WorldSnapshot& snapshot = _snapshot;
    // 試合状態を更新する前に、古いSnapshot全体を拒否します。
    if (m_snapshotApplier.HasAppliedSnapshot() && DeltaSnapshotStream::TickAfter(m_snapshotApplier.GetLastAppliedTick(), snapshot.m_tick))
    {
        return false;
    }

    // 受信一覧から自分のサーバーObjectIdを見つけ、通常の位置上書きに先立って予測対象として指定します。
    const ClientId localClientId = m_connection->GetClientId();
    const PlayerStateSnapshot* localPlayerState = nullptr;
    ObjectId nextLocalPlayerServerObjectId = m_localPlayerServerObjectId;
    for (const PlayerStateSnapshot& playerState : snapshot.m_players)
    {
        if (playerState.m_clientIdValue == localClientId)
        {
            localPlayerState = &playerState;
            nextLocalPlayerServerObjectId = playerState.m_objectIdValue;
            m_snapshotApplier.SetLocallyPredictedObject(nextLocalPlayerServerObjectId);
            break;
        }
    }

    const std::size_t previousObjectCount =
        m_snapshotApplier.GetTrackedObjectCount();

    // 最終得点を受信しても、範囲外の全モデルを結果画面で新規生成する必要はありません。
    WorldSnapshot visibleSnapshot;
    const WorldSnapshot* worldSnapshot = &snapshot;
    if (snapshot.m_isMatchEnded)
    {
        visibleSnapshot = snapshot;
        std::erase_if(visibleSnapshot.m_players, [&](const PlayerStateSnapshot& _player)
        {
            if (_player.m_clientIdValue == localClientId)
            {
                return false;
            }
            return !IsValidObjectId(m_snapshotApplier.FindLocalObject(_player.m_objectIdValue));
        });
        worldSnapshot = &visibleSnapshot;
    }
    // 古いTickのSnapshotはSnapshotApplierが破棄します。
    if (!m_snapshotApplier.Apply(m_world, *worldSnapshot))
    {
        return false;
    }

    // サーバー確定の試合状態へ更新し、停止・再開・中止で不要になった予測履歴や射線演出を整理します。
    const bool wasMatchStarted = m_isMatchStarted;
    const bool wasMatchPaused = m_isMatchPaused;
    m_matchRemainingMilliseconds = snapshot.m_matchRemainingMilliseconds;
    m_isMatchStarted = snapshot.m_isMatchStarted;
    m_isMatchEnded = snapshot.m_isMatchEnded;
    if (m_isMatchEnded || (wasMatchStarted && !m_isMatchStarted)) SetBotControlled(false);
    if (m_isMatchEnded && IsValidClientId(m_matchRejoin.GetClientId()))
    {
        m_matchRejoin.Forget();
    }
    if (HasRetainedMatchResults())
    {
        // 同じ受信処理で続けて切断が届いても、結果画面の戻るボタンを操作可能にします。
        SetMenuInputActive(true);
    }
    m_isMatchPaused = snapshot.m_isMatchPaused;
    const bool inputEpochChanged = m_matchInputEpoch != snapshot.m_matchInputEpoch;
    m_matchInputEpoch = snapshot.m_matchInputEpoch;
    if (inputEpochChanged || m_isMatchPaused || wasMatchPaused != m_isMatchPaused
        || wasMatchStarted != m_isMatchStarted || m_isMatchEnded)
    {
        m_localPlayerPrediction.Reset();
        m_recentCommands.clear();
    }
    if (wasMatchStarted && !m_isMatchStarted)
    {
        ClearShotEffects();
    }
    // 反映できたSnapshotだけを有効受信として通知し、到着間隔・欠損数の統計へ加えます。
    m_localPlayerServerObjectId = nextLocalPlayerServerObjectId;
    m_connection->NotifyValidServerPacket();
    m_connection->NotifyWorldSnapshot(snapshot.m_tick);

    for (const PlayerStateSnapshot& playerState : snapshot.m_players)
    {
        const ObjectId localObjectId =
            m_snapshotApplier.FindLocalObject(playerState.m_objectIdValue);
        GameObject* playerObject = m_world.FindObject(localObjectId);
        RendererComponent* renderer = nullptr;
        if (playerObject != nullptr)
        {
            renderer = playerObject->GetComponent<RendererComponent>();
        }
        if (renderer == nullptr)
        {
            continue;
        }

        // 死亡者は描画を止め、自分が一人称表示の場合も自身のモデルが視界を塞がないよう非表示にします。
        const bool isAlive = playerState.m_lifeState == PLAYER_LIFE_STATE::ALIVE;
        const bool isLocalFirstPerson = playerState.m_clientIdValue == localClientId
            && m_renderSystem.GetCamera().GetViewMode() == CAMERA_VIEW_MODE::FIRST_PERSON;
        renderer->SetEnabled(isAlive && !isLocalFirstPerson);
#ifdef _DEBUG
        if (auto* collider = playerObject->GetComponent<CubeCollider3DComponent>())
        {
            collider->SetEnabled(isAlive);
        }
#endif
    }

    // 自分の確定状態をHUDと入力可否へ渡し、必要なら新しいクライアント側オブジェクトを操作対象へ登録します。
    if (localPlayerState != nullptr)
    {
        m_localPlayerSnapshot = *localPlayerState;
        UpdateInputModeFromLifeState(localPlayerState->m_lifeState);
        const ObjectId localObjectId =
            m_snapshotApplier.FindLocalObject(localPlayerState->m_objectIdValue);
        GameObject* localObject = m_world.FindObject(localObjectId);

        if (localObject != nullptr)
        {
            if (m_localPlayerObjectId != localObjectId)
            {
                RegisterLocalPlayerObject(localObjectId);
            }

            constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
            Transform serverTransform = localObject->GetTransform();
            serverTransform.m_position = localPlayerState->m_position;
            serverTransform.m_rotation = Quaternion::CreateFromYawPitchRoll(
                localPlayerState->m_aimYawDegrees * DEGREES_TO_RADIANS,
                0.0f,
                0.0f);

            // サーバーの位置・運動状態と処理済み入力通番を使い、まだ確認されていない操作だけを再計算します。
            m_localPlayerPrediction.Reconcile(
                *localObject,
                serverTransform,
                PlayerMotionState{
                    localPlayerState->m_verticalVelocity,
                    localPlayerState->m_isGrounded,
                    true,
                    localPlayerState->m_isCrouching,
                    localPlayerState->m_isSprinting,
                    static_cast<float>(localPlayerState->m_crouchStep)
                },
                localPlayerState->m_lastProcessedCommandSequence,
                GetTimeSystem().GetFixedDeltaTime(),
                &m_simulation.GetStaticFieldCollision());
        }
    }

    // 20Hzのログ出力を避けるため、同期対象が増減したときだけ出力します。
    if (m_snapshotApplier.GetTrackedObjectCount() != previousObjectCount)
    {
        Logger::Info(
            "[ClientRuntime] WorldSnapshot applied. Tick = "
            + std::to_string(snapshot.m_tick)
            + ", Objects = "
            + std::to_string(m_snapshotApplier.GetTrackedObjectCount()));
    }

    return true;
}

// 切断した接続の複製・入力・HUD状態を初期化します。
void ClientRuntime::ClearDisconnectedWorld()
{
    // JOIN準備でも呼ばれるため、ロビーで予約したBOT操作は対戦接続が作られるまで維持します。
    if (m_connection || m_frontendScene == CLIENT_FRONTEND_SCENE::GAME) SetBotControlled(false);
    StopSpectating();
    deltaReceiver.Reset();
    playerScores.clear();
    m_matchStatus = {};
    m_isBattleRoyaleMapOpen = false;
    snapshotInterest = {};
    // 接続先表示と射線演出を消し、ローカル予測の登録・未確認入力・送信通番を初期状態へ戻します。
    m_confirmedEndpointLabel.clear();
    ClearShotEffects();
    m_simulation.UnregisterPlayerObject(LOCAL_PREDICTION_CLIENT_ID);
    m_localPlayerPrediction.Reset();
    m_recentCommands.clear();
    m_commandSequence = 0;
    ClearPlayerActionInput();
    // 前の接続の演出キューと試合情報を消し、新しい接続で古い動作やHUD表示を再生しないようにします。
    m_playerAnimationStates.clear();
    m_playerActionQueue.Clear();
    m_localActionQueue.Clear();
    m_missingAnimationClipWarnings.clear();
    m_lastRuntimeSettingsRevision = 0;
    m_matchRemainingMilliseconds = 0;
    m_isMatchStarted = false;
    m_isMatchEnded = false;
    m_isMatchPaused = false;
    m_matchInputEpoch = 0;
    m_localPlayerSnapshot.reset();
    m_previousLocalPlayerAudio = {};
    m_previousMatchAudio = {};
    m_hudSystem.GetFeedback().Clear();
    m_isScoreboardHeld = false;
    m_localPlayerObjectId = INVALID_OBJECT_ID;
    m_localPlayerServerObjectId = INVALID_OBJECT_ID;
    m_hasPreviousLocalPlayerTransform = false;
    m_isLocalPlayerDead = false;
    RefreshInputMode();
    // Snapshotが生成した対象とID対応を解除し、ワールドに積まれた破棄予約をここで実行します。
    m_snapshotApplier.Clear(m_world);
    m_world.DestroyObjectProcess();
}
