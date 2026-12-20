// 【サーバーの状態をクライアントへ反映する】
// SnapshotはあるサーバーTick時点のオブジェクト一覧です。Applyで生成・状態更新・消えた対象の破棄を行います。
// サーバーのObjectIdとクライアント内のObjectIdは別なので、m_localObjectIdsで対応付けます。
// 自分のプレイヤーの位置はLocalPlayerPredictionが扱い、他の対象はこのファイルで描画補間します。
//
// 【到着した時刻と表示する時刻を分ける】
// 受信した瞬間に毎回表示位置を飛ばすと、通信間隔の揺らぎがそのままカクつきになります。
// そこで少し過去のm_playbackTickを再生し、その前後のSnapshotから中間の姿勢を計算します。
// 例: Tick100と110があれば、表示Tick105では位置を半分の割合で補間します。
// 最新より先を表示する必要があるときは直近の移動から外挿しますが、外挿時間と水平速度には上限を設けます。

#include "12-Network/BattleProtocolContract.h"
#include "SnapshotApplier.h"
#include "HKGameShared/Network/DeltaSnapshotStream.h"
#include "HKGameShared/World/PlayerStateComponent.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_set>
#include <utility>

#include "02-Debug/Logger.h"

#include "06-World/GameObject.h"

#include "06-World/GameWorld.h"

namespace
{
    constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;

    // 位置と照準に共通の描画時刻を、前後のSnapshot間の割合に変換します。
    float PlaybackRatio(double _tick, const WorldSnapshot& _before, const WorldSnapshot& _after)
    {
        const auto span = _after.m_tick - _before.m_tick;
        if (span == 0) return 1.0f;
        return static_cast<float>(std::clamp((_tick - _before.m_tick) / span, 0.0, 1.0));
    }

    // 観戦するプレイヤー本人の、生存中のサンプルだけを選びます。
    const PlayerStateSnapshot* FindLivingPlayer(const WorldSnapshot& _snapshot, ClientId _clientId)
    {
        for (const auto& player : _snapshot.m_players)
        {
            if (player.m_clientIdValue == _clientId && player.m_lifeState == PLAYER_LIFE_STATE::ALIVE)
                return &player;
        }
        return nullptr;
    }

    // Snapshotから指定ObjectIdの描画Transformを取得する関数
    // 通常のTransform一覧を優先して探し、なければプレイヤーの位置・Yawと補完用Transformから組み立てます。
    bool FindSnapshotTransform(
        const WorldSnapshot& _snapshot,
        ObjectId _serverObjectId,
        const Transform& _fallback,
        Transform& _transform,
        const PlayerStateSnapshot** _player = nullptr)
    {
        const auto transformIt = std::find_if(
            _snapshot.m_transforms.begin(),
            _snapshot.m_transforms.end(),
            [_serverObjectId](const TransformSnapshot& _entry)
            {
                return _entry.m_objectId == _serverObjectId;
            });
        if (transformIt != _snapshot.m_transforms.end())
        {
            _transform = transformIt->m_transform;
            return true;
        }

        const auto playerIt = std::find_if(
            _snapshot.m_players.begin(),
            _snapshot.m_players.end(),
            [_serverObjectId](const PlayerStateSnapshot& _entry)
            {
                return _entry.m_objectIdValue == _serverObjectId;
            });
        if (playerIt == _snapshot.m_players.end())
        {
            return false;
        }

        // プレイヤー用Snapshotには位置と向きの情報を使い、送られていない拡大率などは現在値を残します。
        _transform = _fallback;
        _transform.m_position = playerIt->m_position;
        if (_player) *_player = &*playerIt;
        _transform.m_rotation = Quaternion::CreateFromYawPitchRoll(
            playerIt->m_aimYawDegrees * DEGREES_TO_RADIANS,
            0.0f,
            0.0f);
        return true;
    }

    // 2つのTransformを指定割合で補間する関数
    // 位置・拡大率は線形補間、回転は球面線形補間し、指定割合の中間Transformを返します。
    Transform InterpolateTransform(
        const Transform& _start,
        const Transform& _target,
        float _ratio)
    {
        Transform result;
        result.m_position = Vector3::Lerp(_start.m_position, _target.m_position, _ratio);
        result.m_rotation = Quaternion::Slerp(_start.m_rotation, _target.m_rotation, _ratio);
        result.m_scale = Vector3::Lerp(_start.m_scale, _target.m_scale, _ratio);
        return result;
    }
}

// WorldSnapshotをGameWorldへ反映する関数
// 古いTickを除外し、サーバーから受信済みの状態で対象を生成・更新・破棄予約します。
// 自分の既存キャラクターの位置・回転はLocalPlayerPredictionに任せ、HPや弾数はここで更新します。
// 描画補間用の履歴と適用Tickを保存します。通信受信と毎フレームの補間は別処理です。
bool SnapshotApplier::Apply(GameWorld& _world, const WorldSnapshot& _snapshot)
{
    // 順序が入れ替わって届いた古いSnapshotは黙って破棄します。
    if (m_hasApplied && DeltaSnapshotStream::TickAfter(m_lastAppliedTick, _snapshot.m_tick))
    {
        return false;
    }

    // 描画時刻を挟む2点を選べるよう受信履歴を残し、Tick差で古い履歴を捨てます。
    if (!m_snapshotHistory.empty() && m_snapshotHistory.back().m_tick == _snapshot.m_tick) m_snapshotHistory.back() = _snapshot;
    else m_snapshotHistory.push_back(_snapshot);
    const std::uint32_t historyTickCount = static_cast<std::uint32_t>(
        std::ceil(SNAPSHOT_HISTORY_SECONDS * SIMULATION_TICKS_PER_SECOND));
    while (!m_snapshotHistory.empty()
        && _snapshot.m_tick - m_snapshotHistory.front().m_tick > historyTickCount)
    {
        m_snapshotHistory.pop_front();
    }

    // 一般オブジェクトはサーバーIDで照合し、生成済みなら再利用して受信したTransformを反映します。
    for (const TransformSnapshot& entry : _snapshot.m_transforms)
    {
        if (!IsValidObjectId(entry.m_objectId))
        {
            continue;
        }

        auto it = m_localObjectIds.find(entry.m_objectId);
        GameObject* object = nullptr;
        if (it != m_localObjectIds.end())
        {
            object = _world.FindObject(it->second);
        }

        const bool isNewObject = object == nullptr;

        // 未知のObjectId、または既に破棄されたGameObjectは生成し直します。
        if (object == nullptr)
        {
            object = _world.CreateObject();

            if (object == nullptr)
            {
                continue;
            }

            object->SetName("NetObject" + std::to_string(entry.m_objectId));
            m_localObjectIds[entry.m_objectId] = object->GetId();

            if (m_objectCreatedFunc)
            {
                m_objectCreatedFunc(*object);
            }
        }

        // 自分の既存オブジェクトはLocalPlayerPredictionで調停するため、通常の位置上書きと補間から外します。
        if (!isNewObject && entry.m_objectId == m_locallyPredictedServerObjectId)
        {
            m_interpolationStates.erase(entry.m_objectId);
            continue;
        }

        // 計算用の姿勢は受信値へ更新します。新規対象だけ描画姿勢も直ちに合わせ、既存対象は毎フレームの補間に任せます。
        object->GetTransform() = entry.m_transform;

        if (isNewObject)
        {
            object->SetRenderTransform(entry.m_transform);
            m_interpolationStates[entry.m_objectId] = InterpolationState{};
        }
        else
        {
            m_interpolationStates.try_emplace(entry.m_objectId);
        }
    }

    // プレイヤーは専用の状態一覧から復元し、初登場ならClientIdを持つオブジェクトを生成します。
    for (const PlayerStateSnapshot& entry : _snapshot.m_players)
    {
        auto it = m_localObjectIds.find(entry.m_objectIdValue);
        GameObject* object = nullptr;
        if (it != m_localObjectIds.end())
        {
            object = _world.FindObject(it->second);
        }
        const bool isNewObject = object == nullptr;

        if (object == nullptr)
        {
            object = _world.CreateObject();
            if (object == nullptr)
            {
                continue;
            }

            object->SetName("NetPlayer" + std::to_string(entry.m_objectIdValue));
            InitializePlayerState(*object, entry.m_clientIdValue);
            m_localObjectIds[entry.m_objectIdValue] = object->GetId();
            if (m_objectCreatedFunc)
            {
                m_objectCreatedFunc(*object);
            }
        }

        // HP・弾薬・戦績などの確定値は、自分のプレイヤーも含めてサーバーの値へそろえます。
        PlayerState* playerState = GetPlayerState(*object);
        if (playerState != nullptr)
        {
            playerState->m_aimYawDegrees = entry.m_aimYawDegrees;
            playerState->m_aimPitchDegrees = entry.m_aimPitchDegrees;
            playerState->m_hp = entry.m_hp;
            playerState->m_lifeState = entry.m_lifeState;
            // 残り時間は受信した今ではなく、Snapshot作成時のTickを基準に期限へ戻します。
            // 切り上げにより、1Tick未満の残り時間を0として早く終了扱いにしないようにします。
            playerState->m_respawnAtTick = _snapshot.m_tick
                + static_cast<std::uint32_t>(std::ceil(
                    static_cast<float>(entry.m_respawnRemainingMilliseconds)
                    * SIMULATION_TICKS_PER_SECOND / 1000.0f));
            playerState->m_currentAmmo = entry.m_currentAmmo;
            playerState->m_isReloading = entry.m_isReloading;
            playerState->m_isAiming = entry.m_isAiming;
            if (entry.m_isReloading)
            {
                playerState->m_reloadCompleteAtTick = _snapshot.m_tick + static_cast<std::uint32_t>(std::ceil(
                    static_cast<float>(entry.m_reloadRemainingMilliseconds)
                    * SIMULATION_TICKS_PER_SECOND / 1000.0f));
            }
            else
            {
                playerState->m_reloadCompleteAtTick = 0;
            }
            playerState->m_killCount = entry.m_killCount;
            playerState->m_deathCount = entry.m_deathCount;
            playerState->m_isMatchWinner = entry.m_isMatchWinner;
        }

        // 接地と上下速度を受信値へ更新し、描画する向きは照準Yawから組み立てます。
        PlayerMotionState& motionState = GetPlayerMotionState(*object);
        motionState.m_verticalVelocity = entry.m_verticalVelocity;
        motionState.m_isGrounded = entry.m_isGrounded;
        motionState.m_isCrouching = entry.m_isCrouching;
        motionState.m_crouchStep = entry.m_crouchStep;
        motionState.m_isSprinting = entry.m_isSprinting;
        motionState.m_isInitialized = true;

        Transform serverTransform = object->GetTransform();
        serverTransform.m_position = entry.m_position;
        serverTransform.m_rotation = Quaternion::CreateFromYawPitchRoll(
            entry.m_aimYawDegrees * DEGREES_TO_RADIANS,
            0.0f,
            0.0f);

        // 自分の既存プレイヤーは位置・回転の上書きをここで止め、後続の予測調停で未確認入力を再適用します。
        if (!isNewObject
            && entry.m_objectIdValue == m_locallyPredictedServerObjectId)
        {
            m_interpolationStates.erase(entry.m_objectIdValue);
            continue;
        }

        object->GetTransform() = serverTransform;
        if (isNewObject)
        {
            object->SetRenderTransform(serverTransform);
            m_interpolationStates[entry.m_objectIdValue] = InterpolationState{};
        }
        else
        {
            m_interpolationStates.try_emplace(entry.m_objectIdValue);
        }
    }

    // 今回の完全な一覧から消えた対象を破棄予約し、存在しない相手が画面に残るのを防ぎます。
    DestroyMissingObjects(_world, _snapshot);

    m_lastAppliedTick = _snapshot.m_tick;
    m_hasApplied = true;
    // 最初の受信時だけ、最新Tickから設定遅延分だけ戻した位置を描画再生の開始点にします。
    if (!m_hasPlaybackTick)
    {
        m_playbackTick = (std::max)(
            0.0,
            static_cast<double>(_snapshot.m_tick)
                - GetEffectiveDelaySeconds() * SIMULATION_TICKS_PER_SECOND);
        m_hasPlaybackTick = true;
    }

    return true;
}

// Snapshot間の描画用Transformを補間する関数
// 遅らせた再生Tickの前後を補間し、履歴より先は上限付きで外挿します。残る表示誤差を補正して描画へ反映します。
void SnapshotApplier::UpdateInterpolation(GameWorld& _world, float _deltaTime)
{
    if (!std::isfinite(_deltaTime)
        || _deltaTime <= 0.0f
        || m_snapshotHistory.empty())
    {
        return;
    }

    const double newestTick = static_cast<double>(m_snapshotHistory.back().m_tick);
    if (m_isPlaybackResetRequested || !m_hasPlaybackTick)
    {
        m_playbackTick = (std::max)(
            0.0,
            newestTick
                - GetEffectiveDelaySeconds() * SIMULATION_TICKS_PER_SECOND);
        m_hasPlaybackTick = true;
        m_isPlaybackResetRequested = false;
    }
    else
    {
        // 最新受信Tickより遅らせて再生し、到着の揺らぎを吸収します。遅れすぎた場合だけ再生を加速します。
        const double normalAdvance = static_cast<double>(_deltaTime) * SIMULATION_TICKS_PER_SECOND;
        const double targetPlaybackTick = (std::max)(
            0.0,
            newestTick
                - GetEffectiveDelaySeconds() * SIMULATION_TICKS_PER_SECOND);
        const double playbackLag = targetPlaybackTick - m_playbackTick;
        const float catchUpThreshold =
            PLAYBACK_CATCH_UP_THRESHOLD_SECONDS * SIMULATION_TICKS_PER_SECOND;
        double playbackAdvance = normalAdvance;
        if (playbackLag >= catchUpThreshold)
        {
            playbackAdvance = (std::min)(
                playbackLag,
                normalAdvance * MAX_PLAYBACK_CATCH_UP_RATE);
        }
        else if (m_isAdaptiveDelayEnabled)
        {
            // 自動調整では遅延が少しずつ変わるため、再生位置を飛ばさず再生速度を最大±10%変えて目標へ寄せます。
            const double lagSeconds = playbackLag / SIMULATION_TICKS_PER_SECOND;
            const double rate = (std::clamp)(
                1.0 + lagSeconds * ADAPTIVE_SLEW_GAIN,
                1.0 - MAX_ADAPTIVE_SLEW_RATE,
                1.0 + MAX_ADAPTIVE_SLEW_RATE);
            playbackAdvance = normalAdvance * rate;
        }
        m_playbackTick += playbackAdvance;
    }
    // 受信停止中に外挿が際限なく進まないよう、最新Tickから進める時間に上限を設けます。
    const double maximumPlaybackTick = newestTick
        + MAX_EXTRAPOLATION_SECONDS * SIMULATION_TICKS_PER_SECOND;
    m_playbackTick = (std::min)(m_playbackTick, maximumPlaybackTick);

    // 最新受信Tickと表示Tickの差を計測し、これまでの最大遅延も更新します。外挿中は差が負になります。
    m_playbackDelayTicks = static_cast<float>(newestTick - m_playbackTick);
    if (m_playbackDelayTicks > m_maximumPlaybackDelayTicks)
    {
        m_maximumPlaybackDelayTicks = m_playbackDelayTicks;
    }
    // 現在と最大の遅延をミリ秒へ換算し、1秒ごとに診断ログへ出力します。
    m_playbackTelemetryElapsedSeconds += _deltaTime;
    if (m_playbackTelemetryElapsedSeconds >= 1.0f)
    {
        Logger::Info(
            "[SnapshotApplier] Playback telemetry. NewestTick = "
            + std::to_string(static_cast<std::uint32_t>(newestTick))
            + ", PlaybackTick = "
            + std::to_string(m_playbackTick)
            + ", DelayMs = "
            + std::to_string(
                m_playbackDelayTicks * 1000.0f / SIMULATION_TICKS_PER_SECOND)
            + ", MaxDelayMs = "
            + std::to_string(
                m_maximumPlaybackDelayTicks * 1000.0f / SIMULATION_TICKS_PER_SECOND));
        m_playbackTelemetryElapsedSeconds = 0.0f;
    }

    // 表示Tickを挟む前後のSnapshotを探します。履歴の範囲外では同じ端のSnapshotが両方に入ります。
    const WorldSnapshot* beforeSnapshot = nullptr;
    const WorldSnapshot* afterSnapshot = nullptr;
    if (!FindPlaybackSnapshotBracket(beforeSnapshot, afterSnapshot))
    {
        return;
    }

    const float ratio = PlaybackRatio(m_playbackTick, *beforeSnapshot, *afterSnapshot);
    for (auto& [serverObjectId, state] : m_interpolationStates)
    {
        // 自分のキャラクターはローカル予測が描画位置を決めるため、この補間の対象から外します。
        if (serverObjectId == m_locallyPredictedServerObjectId)
        {
            continue;
        }
        // サーバー側のIDをクライアント内のIDへ変換し、対応するGameObjectが存在する場合だけ進めます。
        const auto localObjectIt = m_localObjectIds.find(serverObjectId);
        if (localObjectIt == m_localObjectIds.end())
        {
            continue;
        }

        GameObject* object = _world.FindObject(localObjectIt->second);
        if (object == nullptr)
        {
            continue;
        }

        // 前後のSnapshotから同じ対象の姿勢を取得します。どちらかに対象がなければ今回の描画更新を見送ります。
        const PlayerStateSnapshot* beforePlayer = nullptr;
        const PlayerStateSnapshot* afterPlayer = nullptr;
        Transform beforeTransform;
        Transform afterTransform;
        // プレイヤーSnapshotに含まれない拡大率などは、現在の正式Transformから補います。
        const Transform fallback = object->GetTransform();
        if (!FindSnapshotTransform(
                *beforeSnapshot,
                serverObjectId,
                fallback,
                beforeTransform, &beforePlayer))
        {
            continue;
        }
        if (!FindSnapshotTransform(
                *afterSnapshot,
                serverObjectId,
                fallback,
                afterTransform, &afterPlayer))
        {
            continue;
        }

        // 位置と同じ再生時刻で姿勢を切り替え、足音・観戦視点・名前の表示を揃えます。
        const auto* playbackPlayer = ratio >= 1.0f ? afterPlayer : beforePlayer;
        if (playbackPlayer)
        {
            auto& motion = GetPlayerMotionState(*object);
            motion.m_isCrouching = playbackPlayer->m_isCrouching;
            motion.m_crouchStep = beforePlayer && afterPlayer &&
                beforePlayer->m_lifeState == afterPlayer->m_lifeState && beforePlayer->m_deathCount == afterPlayer->m_deathCount
                ? std::lerp(static_cast<float>(beforePlayer->m_crouchStep), static_cast<float>(afterPlayer->m_crouchStep),
                    std::clamp(static_cast<float>(ratio), 0.0f, 1.0f))
                : static_cast<float>(playbackPlayer->m_crouchStep);
            motion.m_isSprinting = playbackPlayer->m_isSprinting;
        }

        // 受信姿勢を基準に、前後が異なるSnapshotなら表示Tickに合う中間の姿勢を計算します。
        Transform desiredTransform = beforeTransform;
        if (beforeSnapshot != afterSnapshot)
        {
            desiredTransform = InterpolateTransform(
                beforeTransform,
                afterTransform,
                ratio);
        }
        else if (m_playbackTick > newestTick && m_snapshotHistory.size() >= 2)
        {
            // 表示Tickが最新受信Tickを越えた場合は、直近2件の位置変化から先の位置を予測する外挿へ進みます。
            const WorldSnapshot& previousSnapshot =
                m_snapshotHistory[m_snapshotHistory.size() - 2];
            Transform previousTransform;
            if (FindSnapshotTransform(
                previousSnapshot,
                serverObjectId,
                fallback,
                previousTransform))
            {
                const float tickSpan = static_cast<float>(
                    beforeSnapshot->m_tick - previousSnapshot.m_tick);
                if (tickSpan > 0.0f)
                {
                    // 直近2点から移動速度を推定します。水平成分は上限を設け、受信位置の飛びを外挿で増幅しません。
                    Vector3 velocityPerTick =
                        (beforeTransform.m_position - previousTransform.m_position) / tickSpan;
                    Vector3 horizontalVelocity{
                        velocityPerTick.x * SIMULATION_TICKS_PER_SECOND,
                        0.0f,
                        velocityPerTick.z * SIMULATION_TICKS_PER_SECOND
                    };
                    const float horizontalSpeed = horizontalVelocity.Length();
                    const float speedLimit = playbackPlayer && playbackPlayer->m_isSprinting
                        ? static_cast<float>(BattleProtocolContract::SprintSpeed) : MAX_REMOTE_PLAYER_SPEED;
                    if (horizontalSpeed > speedLimit)
                    {
                        const float scale = speedLimit / horizontalSpeed;
                        velocityPerTick.x *= scale;
                        velocityPerTick.z *= scale;
                    }
                    desiredTransform.m_position += velocityPerTick
                        * static_cast<float>(m_playbackTick - newestTick);
                }
            }
        }

        // 初回は前フレームの補間目標がないので差分移動を計算せず、そのまま表示して基準を作ります。
        if (!state.m_hasPreviousDesired)
        {
            object->SetRenderTransform(desiredTransform);
            state.m_previousDesired = desiredTransform;
            state.m_hasPreviousDesired = true;
            continue;
        }

        const Transform currentRender = object->GetRenderTransform();
        // 補間目標そのものの移動は毎フレーム反映し、表示に残った位置誤差だけを速度制限付きで補正します。
        const Vector3 baseMovement =
            desiredTransform.m_position - state.m_previousDesired.m_position;
        Transform correctedTransform = desiredTransform;
        correctedTransform.m_position = currentRender.m_position + baseMovement;
        const Vector3 correction =
            desiredTransform.m_position - correctedTransform.m_position;
        const float correctionDistance = correction.Length();
        // 大きな飛びまでゆっくり追従すると誤った位置を長く表示するため、閾値以上は目標へ即座に合わせます。
        if (correctionDistance >= IMMEDIATE_CORRECTION_DISTANCE)
        {
            correctedTransform.m_position = desiredTransform.m_position;
        }
        else if (correctionDistance > 0.0f)
        {
            const float correctionStep = (std::min)(
                correctionDistance,
                m_remoteCorrectionSpeed * _deltaTime);
            correctedTransform.m_position +=
                correction / correctionDistance * correctionStep;
        }
        correctedTransform.m_rotation = desiredTransform.m_rotation;
        correctedTransform.m_scale = desiredTransform.m_scale;
        object->SetRenderTransform(correctedTransform);
        state.m_previousDesired = desiredTransform;
    }
}

// 位置と同じ再生Tickで照準を補間します。左右の角度境界は短い向きに回り、最新値の先では止めます。
bool SnapshotApplier::TryGetPlaybackPlayerAim(ClientId _clientId, float& _yawDegrees, float& _pitchDegrees) const
{
    const WorldSnapshot* before = nullptr;
    const WorldSnapshot* after = nullptr;
    if (!FindPlaybackSnapshotBracket(before, after)) return false;

    const auto* start = FindLivingPlayer(*before, _clientId);
    const auto* end = before == after ? start : FindLivingPlayer(*after, _clientId);
    if (start && end && start->m_objectIdValue == end->m_objectIdValue)
    {
        const float ratio = PlaybackRatio(m_playbackTick, *before, *after);
        _yawDegrees = start->m_aimYawDegrees + std::remainder(end->m_aimYawDegrees - start->m_aimYawDegrees, 360.0f) * ratio;
        _pitchDegrees = std::lerp(start->m_aimPitchDegrees, end->m_aimPitchDegrees, ratio);
        return true;
    }

    // 観戦先が新しく関心範囲に入った直後は、最初の受信角度を起点に再生します。
    const auto* sample = end ? end : start;
    if (!sample)
    {
        for (const auto& snapshot : m_snapshotHistory)
        {
            if (snapshot.m_tick <= after->m_tick) continue;
            sample = FindLivingPlayer(snapshot, _clientId);
            if (sample) break;
        }
    }
    if (!sample) return false;
    _yawDegrees = sample->m_aimYawDegrees;
    _pitchDegrees = sample->m_aimPitchDegrees;
    return true;
}

// 現在の再生Tickに対応する他プレイヤーの離散モーション状態を取得する関数
// ローカルIDを逆引きし、表示時刻に対応するSnapshotから接地状態と鉛直速度を補間せず取得します。
bool SnapshotApplier::TryGetPlaybackPlayerMotion(
    ObjectId _localObjectId,
    PlayerMotionState& _out) const
{
    // 描画対象のローカルIDからサーバーIDを逆引きし、自分の予測対象は履歴参照から除外します。
    const auto serverObjectIt = std::find_if(
        m_localObjectIds.begin(),
        m_localObjectIds.end(),
        [_localObjectId](const auto& _entry)
        {
            return _entry.second == _localObjectId;
        });
    if (serverObjectIt == m_localObjectIds.end()
        || serverObjectIt->first == m_locallyPredictedServerObjectId)
    {
        return false;
    }

    const WorldSnapshot* beforeSnapshot = nullptr;
    const WorldSnapshot* afterSnapshot = nullptr;
    if (!FindPlaybackSnapshotBracket(beforeSnapshot, afterSnapshot))
    {
        return false;
    }

    // 離散状態は補間せず、次のSnapshotのTickへ到達するまでは直前の状態を使います。
    const WorldSnapshot* selectedSnapshot = beforeSnapshot;
    if (beforeSnapshot == afterSnapshot
        || m_playbackTick >= static_cast<double>(afterSnapshot->m_tick))
    {
        selectedSnapshot = afterSnapshot;
    }
    // 選んだ表示時刻のSnapshotから同じ対象を探し、その時点の上下速度と接地状態をアニメーションへ渡します。
    const auto playerIt = std::find_if(
        selectedSnapshot->m_players.begin(),
        selectedSnapshot->m_players.end(),
        [serverObjectId = serverObjectIt->first](const PlayerStateSnapshot& _entry)
        {
            return _entry.m_objectIdValue == serverObjectId;
        });
    if (playerIt == selectedSnapshot->m_players.end())
    {
        return false;
    }

    _out.m_verticalVelocity = playerIt->m_verticalVelocity;
    _out.m_isGrounded = playerIt->m_isGrounded;
    _out.m_isCrouching = playerIt->m_isCrouching;
    _out.m_crouchStep = playerIt->m_crouchStep;
    _out.m_isSprinting = playerIt->m_isSprinting;
    _out.m_isInitialized = true;
    return true;
}

// 他プレイヤーの遅延表示と補正速度を変更する関数
// 遅延と速度を許容範囲へ制限し、再生開始済みなら次回更新時に再生Tickを設定し直します。
void SnapshotApplier::SetRemoteInterpolationSettings(
    std::uint32_t _delayMilliseconds,
    float _correctionSpeed)
{
    const std::uint32_t clampedDelay = (std::min)(
        _delayMilliseconds,
        std::uint32_t{ 1000 });
    const float requestedDelaySeconds = static_cast<float>(clampedDelay) / 1000.0f;
    const bool delayChanged = requestedDelaySeconds != m_remoteInterpolationDelaySeconds;
    m_remoteInterpolationDelaySeconds = requestedDelaySeconds;
    if (delayChanged)
    {
        // サーバー設定が変わったら、自動調整もその値から始め直します。
        m_adaptiveDelay.Reset(m_remoteInterpolationDelaySeconds);
    }
    if (std::isfinite(_correctionSpeed))
    {
        m_remoteCorrectionSpeed = (std::clamp)(_correctionSpeed, 0.0f, 10.0f);
    }
    else
    {
        m_remoteCorrectionSpeed = 2.5f;
    }
    // まだSnapshotを受信していない場合は、初回Applyが新設定で再生位置を初期化します。
    // 補正速度だけの変更では再生時刻を飛ばさない。既に待機中のリセット要求も消さない。
    if (delayChanged)
    {
        if (m_hasPlaybackTick)
        {
            m_isPlaybackResetRequested = true;
        }
    }
}

// 補間遅延の自動調整を切り替える関数
// 有効化は現在の遅延から調整を始め、無効化はサーバー設定の固定遅延へ戻すため再生位置を設定し直します。
void SnapshotApplier::SetAdaptiveDelayEnabled(bool _isEnabled)
{
    if (m_isAdaptiveDelayEnabled == _isEnabled)
    {
        return;
    }
    if (_isEnabled)
    {
        m_adaptiveDelay.Reset(m_remoteInterpolationDelaySeconds);
    }
    else if (m_hasPlaybackTick)
    {
        m_isPlaybackResetRequested = true;
    }
    m_isAdaptiveDelayEnabled = _isEnabled;
}

// 自動調整の遅延を更新する関数
// 無効時は何もせず、有効時は到着の揺らぎから求めた目標へ現在の遅延を近づけます。
void SnapshotApplier::UpdateAdaptiveDelay(
    float _jitterSeconds,
    float _deltaTime)
{
    if (!m_isAdaptiveDelayEnabled)
    {
        return;
    }
    m_adaptiveDelay.Update(_jitterSeconds, _deltaTime);
}

// 再生に使う補間遅延を取得する関数
// 自動調整が有効ならその遅延、無効ならサーバー設定の遅延を返します。
float SnapshotApplier::GetEffectiveDelaySeconds() const
{
    if (m_isAdaptiveDelayEnabled)
    {
        return m_adaptiveDelay.GetDelaySeconds();
    }
    return m_remoteInterpolationDelaySeconds;
}

// 生成時の初期化処理を設定する関数
// Applyで新しく生成したGameObjectに対して呼ぶ初期化コールバックを保存します。
void SnapshotApplier::SetObjectCreatedCallback(ObjectCreatedFunc _func)
{
    m_objectCreatedFunc = std::move(_func);
}

// ローカル予測対象のサーバーObjectIdを設定する関数
// 予測対象のIDを更新し、旧対象と新対象の補間状態を消して通常の描画補間から切り離します。
void SnapshotApplier::SetLocallyPredictedObject(ObjectId _serverObjectId)
{
    if (m_locallyPredictedServerObjectId == _serverObjectId)
    {
        return;
    }

    m_interpolationStates.erase(m_locallyPredictedServerObjectId);
    m_locallyPredictedServerObjectId = _serverObjectId;
    m_interpolationStates.erase(m_locallyPredictedServerObjectId);
}

// 反映状態を初期化する関数
// ID対応表・履歴・補間状態・Tickを初期値へ戻します。GameWorldのオブジェクトは破棄しません。
void SnapshotApplier::Reset()
{
    m_localObjectIds.clear();
    m_interpolationStates.clear();
    m_snapshotHistory.clear();
    m_locallyPredictedServerObjectId = INVALID_OBJECT_ID;
    m_lastAppliedTick = 0;
    m_playbackTick = 0.0;
    m_playbackDelayTicks = 0.0f;
    m_maximumPlaybackDelayTicks = 0.0f;
    m_playbackTelemetryElapsedSeconds = 0.0f;
    m_hasPlaybackTick = false;
    m_isPlaybackResetRequested = false;
    m_hasApplied = false;
    // 再接続では通信統計も初めからになるため、自動調整もサーバー設定の値から始め直します。
    m_adaptiveDelay.Reset(m_remoteInterpolationDelaySeconds);
}

// 同期オブジェクトと反映状態をまとめて解除する関数
// 追跡中の全ローカルオブジェクトを破棄予約してから、Resetで対応表と履歴を消します。
void SnapshotApplier::Clear(GameWorld& _world)
{
    // 対応Mapを消す前に追跡Objectを破棄予約する。
    for (const auto& [serverObjectId, localObjectId] : m_localObjectIds)
    {
        (void)serverObjectId;
        _world.DestroyObjectRequest(localObjectId);
    }
    Reset();
}

// サーバーObjectIdからローカルObjectIdを検索する関数
// サーバーIDを対応表で検索し、見つからなければINVALID_OBJECT_IDを返します。
ObjectId SnapshotApplier::FindLocalObject(ObjectId _serverObjectId) const
{
    const auto it = m_localObjectIds.find(_serverObjectId);

    if (it == m_localObjectIds.end())
    {
        return INVALID_OBJECT_ID;
    }

    return it->second;
}

// 最後に反映したTickを取得する関数
// Applyが最後に受理したSnapshotのTickを返します。
std::uint32_t SnapshotApplier::GetLastAppliedTick() const
{
    return m_lastAppliedTick;
}

// 反映中のオブジェクト数を取得する関数
// サーバーIDとローカルIDの対応表に登録されている件数を返します。
std::size_t SnapshotApplier::GetTrackedObjectCount() const
{
    return m_localObjectIds.size();
}

// 保持中のWorldSnapshot履歴数を取得する関数
// 補間用に保持しているSnapshot履歴の件数を返します。
std::size_t SnapshotApplier::GetSnapshotHistoryCount() const
{
    return m_snapshotHistory.size();
}

// 最新Snapshotと再生位置の差を取得する関数
// 補間更新時に記録した最新Tickから再生Tickを引いた値を返します。外挿中は負になることがあります。
float SnapshotApplier::GetPlaybackDelayTicks() const
{
    return m_playbackDelayTicks;
}

// セッション中に観測した最大の再生遅延を取得する関数
// 補間更新で記録してきた再生遅延の最大値をTick単位で返します。
float SnapshotApplier::GetMaximumPlaybackDelayTicks() const
{
    return m_maximumPlaybackDelayTicks;
}

// 現在のSnapshot再生Tickを取得する関数
// 描画補間の基準となる再生時刻を、小数を含むTick値で返します。
double SnapshotApplier::GetPlaybackTick() const
{
    return m_playbackTick;
}

// 保持中の最新SnapshotのTickを取得する関数
// 履歴末尾のTickを返し、まだ履歴がなければ0を返します。
std::uint32_t SnapshotApplier::GetNewestSnapshotTick() const
{
    if (m_snapshotHistory.empty())
    {
        return 0;
    }
    return m_snapshotHistory.back().m_tick;
}

// 現在の再生Tickを挟むSnapshotを取得する関数
// 再生Tick以上の最初の履歴を探して前後を返し、履歴範囲外なら両方に同じ端のSnapshotを返します。
bool SnapshotApplier::FindPlaybackSnapshotBracket(
    const WorldSnapshot*& _before,
    const WorldSnapshot*& _after) const
{
    _before = nullptr;
    _after = nullptr;
    if (m_snapshotHistory.empty())
    {
        return false;
    }

    // 履歴外の時刻では端のSnapshotを両側に返し、呼び出し側で静止または外挿を選べるようにします。
    const auto afterIt = std::lower_bound(
        m_snapshotHistory.begin(),
        m_snapshotHistory.end(),
        m_playbackTick,
        [](const WorldSnapshot& _snapshot, double _tick)
        {
            return static_cast<double>(_snapshot.m_tick) < _tick;
        });
    if (afterIt == m_snapshotHistory.begin())
    {
        _before = &m_snapshotHistory.front();
        _after = _before;
    }
    else if (afterIt == m_snapshotHistory.end())
    {
        _before = &m_snapshotHistory.back();
        _after = _before;
    }
    else
    {
        _after = &*afterIt;
        _before = &*(afterIt - 1);
    }
    return true;
}

// Snapshotから消えたGameObjectを破棄予約する関数
// 今回のSnapshotに含まれるIDを集め、含まれない追跡対象を破棄予約してID対応と補間状態を消します。
void SnapshotApplier::DestroyMissingObjects(
    GameWorld& _world,
    const WorldSnapshot& _snapshot)
{
    // Snapshotは差分ではなく存在するオブジェクトの一覧です。今回含まれない追跡対象は破棄します。
    std::unordered_set<ObjectId> receivedObjectIds;
    receivedObjectIds.reserve(_snapshot.m_transforms.size() + _snapshot.m_players.size());

    for (const TransformSnapshot& entry : _snapshot.m_transforms)
    {
        receivedObjectIds.insert(entry.m_objectId);
    }

    for (const PlayerStateSnapshot& entry : _snapshot.m_players)
    {
        receivedObjectIds.insert(entry.m_objectIdValue);
    }

    for (auto it = m_localObjectIds.begin(); it != m_localObjectIds.end();)
    {
        if (receivedObjectIds.find(it->first) != receivedObjectIds.end())
        {
            ++it;
            continue;
        }

        const ObjectId serverObjectId = it->first;
        _world.DestroyObjectRequest(it->second);
        m_interpolationStates.erase(serverObjectId);
        it = m_localObjectIds.erase(it);
    }
}
