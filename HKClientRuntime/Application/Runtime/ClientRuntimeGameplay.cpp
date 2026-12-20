#include "ClientRuntime.h"
#include "HKGameShared/Network/CombatEventSerializer.h"
#include "ClientRuntimeConstants.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include "02-Debug/Logger.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "06-World/GameObject.h"
#include "11-Component/02-Renderer/RendererComponent.h"

// 固定更新・予測補間・音声の更新。
using ClientRuntimeConstants::LOCAL_PREDICTION_CLIENT_ID;
using ClientRuntimeConstants::ADAPTIVE_DELAY_MIN_SNAPSHOT_COUNT;
using ClientRuntimeConstants::SERVER_TICK_RATE;

namespace
{
    constexpr std::uint32_t LOCAL_FIRE_INTERVAL_TICKS = 7;

}

/**
 * @brief クライアント側のワールドとプレイヤー基準カメラを更新する関数です。
 * @details 固定更新と予測補正を進め、自分の描画補間・他者のSnapshot補間・演出・HUDを更新します。
 * @param[in] _deltaTime 前回フレームからの経過時間です。
 */
void ClientRuntime::UpdateClient(float _deltaTime)
{
    if (!IsRunning())
    {
        return;
    }

    // 生成予約を反映してから通常更新と固定更新を進め、今回の正式なゲーム状態を確定します。
    m_world.CreateObjectProcess();
    m_world.Update(_deltaTime);
    RunFixedSimulation();

    GameObject* localPlayerObject = m_world.FindObject(m_localPlayerObjectId);
    if (localPlayerObject != nullptr)
    {
        const bool isCorrectionActive = !m_isMatchPaused
            && m_localPlayerPrediction.IsCorrectionActive();
        if (!m_isMatchPaused)
        {
            m_localPlayerPrediction.Update(*localPlayerObject, _deltaTime);
        }

        // 予測誤差の補正中はその描画姿勢を優先し、補正していないときだけ固定更新間の姿勢を補間します。
        if (isCorrectionActive)
        {
            m_previousLocalPlayerTransform = localPlayerObject->GetTransform();
            m_previousLocalCrouchStep = GetPlayerMotionState(*localPlayerObject).m_crouchStep;
            m_hasPreviousLocalPlayerTransform = true;
        }
        else if (m_hasPreviousLocalPlayerTransform)
        {
            const Transform& currentTransform = localPlayerObject->GetTransform();
            const float interpolationAlpha = GetTimeSystem().GetFixedUpdateAlpha();
            Transform renderTransform;
            renderTransform.m_position = Vector3::Lerp(
                m_previousLocalPlayerTransform.m_position,
                currentTransform.m_position,
                interpolationAlpha);
            renderTransform.m_rotation = Quaternion::Slerp(
                m_previousLocalPlayerTransform.m_rotation,
                currentTransform.m_rotation,
                interpolationAlpha);
            renderTransform.m_scale = Vector3::Lerp(
                m_previousLocalPlayerTransform.m_scale,
                currentTransform.m_scale,
                interpolationAlpha);
            localPlayerObject->SetRenderTransform(renderTransform);
        }
    }

    // 到着の揺らぎが十分な件数で測れてから、補間遅延を通信状態に合わせて調整します。
    if (m_connection.has_value()
        && m_connection->GetSnapshotReceivedCount() >= ADAPTIVE_DELAY_MIN_SNAPSHOT_COUNT)
    {
        const float jitterSeconds =
            std::chrono::duration<float>(m_connection->GetSnapshotJitter()).count();
        m_snapshotApplier.UpdateAdaptiveDelay(jitterSeconds, _deltaTime);
    }

    // 他者の姿勢をSnapshot履歴で補間した後、その描画位置を使ってアニメーションなどの表示を更新します。
    m_snapshotApplier.UpdateInterpolation(m_world, _deltaTime);

    if (!m_isHeadless)
    {
        UpdatePlayerAnimations(_deltaTime);
        // 一人称でも視点の高さだけは描画中の屈伸に合わせ、移動そのものには遅延を足しません。
        if (localPlayerObject && m_isCameraFollowEnabled && !IsValidClientId(m_spectatedClientId))
        {
            const auto& position = localPlayerObject->GetRenderTransform().m_position;
            const float offset = PlayerPresentation::GetVisualViewOffset(GetVisualCrouchWeight(*localPlayerObject));
            m_renderSystem.GetCamera().SetFollowTarget({position.x, position.y + offset, position.z});
        }
        UpdateSpectatorCamera();
        m_animationSystem.Update(m_world, _deltaTime);
    }

    if (!m_isHeadless && m_isCameraFollowEnabled)
    {
        m_renderSystem.GetCamera().UpdateFollow(_deltaTime);
    }

    if (m_isOfflinePlaySession)
    {
        UpdateOfflinePlayerSnapshot();
    }

    if (!m_isHeadless)
    {
        UpdateAudio();
        m_hudSystem.UpdateFeedback(_deltaTime);
    }

    m_world.DestroyObjectProcess();
}

/** @brief バトロワの観戦先の目の位置と照準を、同じ再生時刻で一人称カメラへ反映します。 */
void ClientRuntime::UpdateSpectatorCamera()
{
    const ClientId target = m_matchStatus.spectatorTarget;
    if (m_matchStatus.mode != 5 || !m_isCameraFollowEnabled || m_isMatchEnded || !m_localPlayerSnapshot ||
        m_localPlayerSnapshot->m_lifeState != PLAYER_LIFE_STATE::DEAD ||
        target == INVALID_CLIENT_ID || target == m_localPlayerSnapshot->m_clientIdValue)
    {
        StopSpectating();
        return;
    }
    if (target != m_spectatedClientId) StopSpectating();
    GameObject* object = m_world.FindObject(m_spectatedObjectId);
    if (!object) object = FindPlayerObject(target);
    const auto* state = object ? GetPlayerState(*object) : nullptr;
    if (!state || state->m_lifeState != PLAYER_LIFE_STATE::ALIVE || state->m_clientIdValue != target)
    {
        StopSpectating();
        return;
    }
    auto& camera = m_renderSystem.GetCamera();
    if (!IsValidClientId(m_spectatedClientId))
    {
        m_beforeSpectateView = camera.GetViewMode();
        m_beforeSpectateYaw = camera.GetYawDegrees();
        m_beforeSpectatePitch = camera.GetPitchDegrees();
        camera.SetViewMode(CAMERA_VIEW_MODE::FIRST_PERSON);
    }
    m_spectatedClientId = target;
    m_spectatedObjectId = object->GetId();
    if (auto* renderer = object->GetComponent<RendererComponent>()) renderer->SetEnabled(false);
    const auto& position = object->GetRenderTransform().m_position;
    camera.SetTarget({position.x, position.y + PlayerPresentation::GetVisualViewOffset(GetVisualCrouchWeight(*object)), position.z});
    float yaw = state->m_aimYawDegrees;
    float pitch = state->m_aimPitchDegrees;
    m_snapshotApplier.TryGetPlaybackPlayerAim(target, yaw, pitch);
    camera.Rotate(std::remainder(yaw - camera.GetYawDegrees(), 360.0f), pitch - camera.GetPitchDegrees());
}

/** @brief 観戦が終わったフレームにモデル表示・視点・注視点を元のプレイヤーに戻します。 */
void ClientRuntime::StopSpectating()
{
    if (!IsValidClientId(m_spectatedClientId)) return;
    if (auto* object = m_world.FindObject(m_spectatedObjectId))
    {
        const auto* state = GetPlayerState(*object);
        if (auto* renderer = object->GetComponent<RendererComponent>())
            renderer->SetEnabled(state && state->m_lifeState == PLAYER_LIFE_STATE::ALIVE);
    }
    m_spectatedClientId = INVALID_CLIENT_ID;
    m_spectatedObjectId = INVALID_OBJECT_ID;
    auto& camera = m_renderSystem.GetCamera();
    camera.SetViewMode(m_beforeSpectateView);
    camera.Rotate(m_beforeSpectateYaw - camera.GetYawDegrees(), m_beforeSpectatePitch - camera.GetPitchDegrees());
    if (const auto* local = m_world.FindObject(m_localPlayerObjectId))
    {
        const auto& pos = local->GetRenderTransform().m_position;
        camera.SetTarget({pos.x, pos.y + PlayerPresentation::GetVisualViewOffset(GetVisualCrouchWeight(*local)), pos.z});
    }
    ApplyLocalPlayerViewMode();
    m_isFirstPersonCursorCaptured = false;
}

/**
 * @brief 聴取者と状態変化による効果音を更新する関数です。
 * @details 前回と現在のプレイヤー・試合状態を比較して死亡・リロード・試合進行の音を選び、リスナー位置と音声再生を更新します。
 */
void ClientRuntime::UpdateAudio()
{
    const DirectX::XMFLOAT3 cameraPosition = m_renderSystem.GetCamera().GetPos();
    m_clientAudio.SetListener(
        Vector3{ cameraPosition.x, cameraPosition.y, cameraPosition.z },
        m_renderSystem.GetCamera().GetYawDegrees());

    std::vector<GAME_SOUND> cues;
    LocalPlayerAudioSample localSample;
    if (m_localPlayerSnapshot.has_value())
    {
        localSample.m_hasPlayer = true;
        localSample.m_lifeState = m_localPlayerSnapshot->m_lifeState;
        localSample.m_isReloading = m_localPlayerSnapshot->m_isReloading;
    }
    CollectLocalPlayerCues(m_previousLocalPlayerAudio, localSample, cues);
    m_previousLocalPlayerAudio = localSample;

    const MatchAudioSample matchSample{
        m_isMatchStarted,
        m_isMatchEnded,
        m_isMatchPaused,
        m_matchRemainingMilliseconds };
    CollectMatchCues(m_previousMatchAudio, matchSample, cues);
    m_previousMatchAudio = matchSample;

    for (const GAME_SOUND sound : cues)
    {
        float volume = 1.0f;
        if (sound == GAME_SOUND::COUNTDOWN)
        {
            volume = 0.7f;
        }
        m_clientAudio.Play(sound, volume);
    }
    m_clientAudio.Update();
}

/**
 * @brief サーバー確定の撃破通知を効果音とHUDへ反映する関数です。
 * @details 撃破履歴をHUDへ追加し、自分が攻撃者の場合は撃破音と撃破マーカーも表示します。
 * @param[in] _message 受信した撃破情報です。
 */
void ClientRuntime::HandlePlayerKilled(const PlayerKilledMessage& _message)
{
    // キルログはサーバーが確定した撃破者をそのまま並べます。
    m_hudSystem.GetFeedback().NotifyPlayerKilled(_message.m_killerClientId, _message.m_victimClientId);
    if (m_connection.has_value()
        && _message.m_killerClientId == m_connection->GetClientId())
    {
        m_clientAudio.Play(GAME_SOUND::KILL_CONFIRM, 0.9f);
        m_hudSystem.GetFeedback().NotifyKillConfirmed();
    }
}

// ジャンプと同時に押した場合も離陸を優先する。保持状態は残し、着地後のTickで再評価する。
bool ClientRuntime::ShouldCrouch(const GameObject* _localPlayer) const
{
    if (!m_isCrouchHeld)
    {
        return false;
    }
    if (m_isJumpRequested)
    {
        return false;
    }
    if (_localPlayer == nullptr)
    {
        return false;
    }

    const auto& motion = GetPlayerMotionState(*_localPlayer);
    if (!motion.m_isInitialized)
    {
        // 初回の接地判定は移動処理側で行う。
        return true;
    }
    return motion.m_isGrounded;
}

// 固定Tickごとに送信入力と予測を進める関数
// 送信できた入力を予測履歴へ登録して共有Simulationへ適用し、消費済みの移動・単発要求を解除します。
void ClientRuntime::RunFixedSimulation()
{
    TimeSystem& timeSystem = GetTimeSystem();
    bool isFixedTickExecuted = false;

    while (timeSystem.ShouldRunFixedUpdate())
    {
        // 固定更新前の姿勢を保存し、次の描画でこのTickと更新後のTickの間を補間できるようにします。
        GameObject* localPlayerObject = m_world.FindObject(m_localPlayerObjectId);
        if (localPlayerObject != nullptr)
        {
            m_previousLocalPlayerTransform = localPlayerObject->GetTransform();
            m_previousLocalCrouchStep = GetPlayerMotionState(*localPlayerObject).m_crouchStep;
            m_hasPreviousLocalPlayerTransform = true;
        }

        // 試合停止中は入力送信とゲーム更新を止め、固定更新の時間だけを消費します。
        std::optional<PlayerCommand> sentCommand;
        bool isCrouching = false;
        if (!m_isMatchPaused)
        {
            // 手動と同じコマンド化・送信・本人予測を通し、入力だけを固定Tickごとに置き換えます。
            if (m_bot)
            {
                UpdateBotInput();
            }
            isCrouching = ShouldCrouch(localPlayerObject);
            sentCommand = SendPlayerCommand(isCrouching);
        }

        if (m_isMatchPaused)
        {
        }
        else if (sentCommand.has_value())
        {
            // 送った入力で即座に発砲演出と自分の移動を予測し、サーバーからの確定応答を待たずに操作を表示します。
            // 入力は停止中も送信し、サーバーが確認を返せる状態を維持します。
            const auto interval = std::chrono::ceil<std::chrono::milliseconds>(
                std::chrono::duration<double>(m_connection->GetSnapshotIntervalTicks() / static_cast<double>(SERVER_TICK_RATE)));
            m_localPlayerPrediction.SubmitCommand(
                localPlayerObject,
                sentCommand.value(),
                timeSystem.GetFixedDeltaTime(),
                &m_simulation.GetStaticFieldCollision(),
                interval,
                std::chrono::steady_clock::now(),
                m_connection->GetSmoothedRtt());
            // 天井に阻まれてしゃがみが続く場合も、移動解決後の姿勢で発砲を予測します。
            PredictLocalFire(sentCommand.value());
            m_simulation.FixedTick(m_world, timeSystem.GetFixedDeltaTime());
        }
        else if (IsValidObjectId(m_localPlayerObjectId)
            && m_inputMode == CLIENT_INPUT_MODE::GAMEPLAY)
        {
            // 送信入力を作れずローカル操作対象がある場合は、同じ入力形式を使ってローカルSimulationだけを進めます。
            PlayerCommand localCommand{
                LOCAL_PREDICTION_CLIENT_ID,
                0,
                m_simulation.GetCurrentTick(),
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
            localCommand.m_crouch = isCrouching;
            localCommand.m_sprint = m_isSprintHeld && !localCommand.m_attack;
            const std::array<PlayerCommand, 1> localCommands{ localCommand };
            PredictLocalFire(localCommand);
            m_simulation.FixedTick(m_world, timeSystem.GetFixedDeltaTime(), localCommands);
        }
        else
        {
            m_simulation.FixedTick(m_world, timeSystem.GetFixedDeltaTime());
        }

        // ジャンプは押した瞬間の1Tickだけへ適用し、移動入力は追いつき更新の全Tickで共有します。
        m_isJumpRequested = false;

        timeSystem.ConsumeFixedUpdate();
        isFixedTickExecuted = true;
    }

    if (isFixedTickExecuted)
    {
        m_moveX = 0.0f;
        m_moveZ = 0.0f;
        // 射撃要求は固定Tickまで保持し、押しっぱなしなら次の描画フレームで再設定します。
        m_isAttackRequested = false;
        m_isReloadRequested = false;
    }
}

/**
 * @brief 送信した射撃入力の発砲演出を予測再生する関数です。
 * @details 生存状態・弾薬・発砲間隔を確認し、発砲動作と音を再生します。射線はサーバー確定通知から描画します。
 * @param[in] _command サーバーへ送信済みのPlayerCommandです。
 */
void ClientRuntime::PredictLocalFire(const PlayerCommand& _command)
{
    if (m_isHeadless)
    {
        return;
    }
    if (!m_isMatchStarted)
    {
        return;
    }
    if (!_command.m_attack)
    {
        return;
    }
    if (_command.m_tick < nextPredictedFireTick)
    {
        return;
    }

    GameObject* playerObject = m_world.FindObject(m_localPlayerObjectId);
    if (playerObject == nullptr)
    {
        return;
    }

    if (_command.WantsSprint())
    {
        const bool isSprinting = m_connection
            ? GetPlayerMotionState(*playerObject).m_isSprinting
            : !(GetPlayerMotionState(*playerObject).m_isCrouching
                && m_simulation.GetStaticFieldCollision().OverlapsStandingBody(playerObject->GetTransform().m_position));
        if (isSprinting) return;
    }
    const PlayerState* playerState = GetPlayerState(*playerObject);
    if (playerState == nullptr)
    {
        return;
    }
    if (playerState->m_isReloading)
    {
        return;
    }
    if (playerState->m_currentAmmo == 0)
    {
        // 弾切れの空撃ちは押しっぱなしで連打にならないよう発射間隔の2倍で鳴らします。
        if (playerState->m_lifeState == PLAYER_LIFE_STATE::ALIVE)
        {
            m_clientAudio.Play(GAME_SOUND::EMPTY, 0.8f);
            nextPredictedFireTick = _command.m_tick + LOCAL_FIRE_INTERVAL_TICKS * 2;
        }
        return;
    }

    // 入力Tickへ発砲動作を登録し、自分の予測用の再生時計でアニメーションを開始させます。
    m_localActionQueue.Enqueue(PlayerActionEvent{
        _command.m_clientId,
        _command.m_tick,
        PLAYER_ACTION_TYPE::FIRE});
    // 自分の入力には即応するため、サーバー確定を待たずに予測で発砲音を鳴らします。
    m_clientAudio.Play(GAME_SOUND::FIRE, 1.0f, 0.04f);
    nextPredictedFireTick = _command.m_tick
        + LOCAL_FIRE_INTERVAL_TICKS;
}

/**
 * @brief 試合切替や切断時に残っている射線演出と発砲間隔を初期化します。
 */
void ClientRuntime::ClearShotEffects()
{
    m_shotTraceEffects.Clear();
    nextPredictedFireTick = 0;
}
