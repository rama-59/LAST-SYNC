#include "12-Network/BattleProtocolContract.h"
#include "Simulation.h"
#include "GameCollisionLayers.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/WorldSnapshotBuilder.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "06-World/GameWorld.h"

#include "AmmoTuning.h"

#include "LagCompensation.h"

#include "MatchTuning.h"

#include "HKGameShared/World/PlayerPresentation.h"

#include "ProjectileTuning.h"

#include "Map/MapData.h"

#include "11-Component/01-Collider/Collider3DComponent.h"

#ifndef HK_SERVER_HEADLESS
#include "11-Component/02-Renderer/RendererComponent.h"
#endif

#include "HKGameShared/Physics/PlayerBody.h"

#include "11-Component/01-Collider/CollisionLayer.h"

namespace
{
    constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
    constexpr float RESPAWN_POSITION_EPSILON = 0.05f;
    constexpr float PROJECTILE_RADIUS = 0.15f;
    constexpr std::uint16_t PROJECTILE_DAMAGE = 10;
    constexpr std::uint32_t FIRE_INTERVAL_TICKS = 7;

    /**
     * @brief 水平照準角度から鼻が向く正規化前方方向を生成します。
     * @details Yawのsin・cosをX・Zへ割り当て、Yが0の前方ベクトルを返します。
     * @param[in] _yawDegrees 水平方向の照準角度です。
     * @return Y成分が0の正規化前方方向です。
     */
    Vector3 MakeFacingDirection(float _yawDegrees)
    {
        const float yawRadians = _yawDegrees * DEGREES_TO_RADIANS;
        return Vector3{ std::sin(yawRadians), 0.0f, std::cos(yawRadians) };
    }
}

// 入力からゲーム状態と同期用Snapshotを1Tick進める関数
// 移動・衝突・射撃・ルールを更新して履歴とSnapshotを作ります。一時停止中も同期用Tickと履歴は進めます。
void Simulation::FixedTick(
    GameWorld& _world,
    float _fixedDeltaTime,
    std::span<const PlayerCommand> _commands)
{
    if (std::isfinite(_fixedDeltaTime) && _fixedDeltaTime > 0.0f)
    {
        m_fixedDeltaTime = _fixedDeltaTime;
    }
    if (m_isMatchPaused)
    {
        // 通信同期用のTickとSnapshotは維持し、ゲームプレイ状態だけを停止します。
        RecordPlayerHistory(_world);
        BuildSnapshot(_world);
        ++m_currentTick;
        return;
    }
    // 固定更新Componentを移動・衝突より先に一度だけ進めます。試合停止中は進めません。
    _world.FixedUpdate(_fixedDeltaTime);
    ApplyPlayerCommands(_world, _commands, _fixedDeltaTime);
    UpdateCollision(_world, _fixedDeltaTime);
    RecordPlayerHistory(_world);
    // 移動後の履歴を使って射撃・命中を判定し、死亡や復活まで反映した状態でもう一度履歴を保存します。
    UpdateShooting(_world, _commands);
    UpdateProjectiles(_world, _fixedDeltaTime);
    UpdateGameRules(_world, _fixedDeltaTime);
    RecordPlayerHistory(_world);
    BuildSnapshot(_world);

    ++m_currentTick;
}

// 現在のシミュレーションTickを取得する関数
// 固定更新ごとに増える同期用Tickを返します。ゲームの一時停止中も増加します。
std::uint32_t Simulation::GetCurrentTick() const
{
    return m_currentTick;
}

// ラグ補償の巻き戻し上限を設定する関数
// 有限かつ0以上の値だけを保存し、発砲入力の申告遅延を制限する際に使います。
void Simulation::SetMaxRewindTicks(float _maxRewindTicks)
{
    if (std::isfinite(_maxRewindTicks) && _maxRewindTicks >= 0.0f)
    {
        m_maxRewindTicks = _maxRewindTicks;
    }
}

// サーバーが保持する弾数を取得する関数
// 命中・射程切れで削除されていない実弾の一覧サイズを返します。
std::size_t Simulation::GetServerProjectileCount() const
{
    return m_serverProjectiles.size();
}

// サーバーの実弾一覧を参照する関数
// 各弾の位置・残射程・巻き戻し基準Tickを保持する配列を読み取り専用参照で返します。
const std::vector<ServerProjectile>& Simulation::GetServerProjectiles() const
{
    return m_serverProjectiles;
}

// 射手別の弾判定結果を取得する関数
// ClientIdごとに保存した命中結果と適用巻き戻し量の対応表を参照で返します。
const std::unordered_map<ClientId, ProjectileTelemetry>&
Simulation::GetProjectileTelemetry() const
{
    return m_projectileTelemetry;
}

// 待機中の試合をサーバー操作で開始する関数
// 登録プレイヤーの戦績・弾薬を初期化して開始Tickを保存し、入力世代を進めて試合を開始状態へ移します。
bool Simulation::StartMatch(GameWorld& _world)
{
    if (!CanStartMatch())
    {
        return false;
    }

    // 登録済みプレイヤーの戦績と弾薬・射撃期限を新しい試合用に戻します。
    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        (void)clientId;
        GameObject* object = _world.FindObject(objectId);
        PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (state == nullptr)
        {
            continue;
        }
        state->m_killCount = 0;
        state->m_deathCount = 0;
        state->m_isMatchWinner = false;
        state->m_currentAmmo = AmmoTuning::MAGAZINE_SIZE;
        state->m_isReloading = false;
        state->m_isAiming = false;
        state->m_reloadCompleteAtTick = 0;
        state->m_nextFireAllowedTick = m_currentTick;
    }
    // 開始時刻と入力世代を更新し、待機中に送られた古い世代の入力を区別できるようにします。
    m_matchStartTick = m_currentTick;
    ++m_matchInputEpoch;
    m_isMatchStarted = true;
    m_isMatchEnded = false;
    m_isMatchPaused = false;
    return true;
}

/**
 * @brief 進行中または終了済みの試合を待機状態へ戻す関数です。
 * @details プレイヤーの生存・弾薬状態を戻し、弾・通知・位置履歴を消去して入力世代を進め、待機状態へ移します。
 * @param[in,out] _world 初期化するプレイヤー状態を持つGameWorldです。
 * @return 中止できた場合はtrueを返します。
 */
bool Simulation::CancelMatch(GameWorld& _world)
{
    if (!m_isMatchStarted && !m_isMatchEnded)
    {
        return false;
    }

    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        (void)clientId;
        GameObject* object = _world.FindObject(objectId);
        PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (object == nullptr || state == nullptr)
        {
            continue;
        }

        // 死亡やリロード中の状態を解除し、待機中に操作・表示できるプレイヤー状態へ戻します。
        state->m_hp = PlayerState::MAX_HP;
        state->m_lifeState = PLAYER_LIFE_STATE::ALIVE;
        state->m_respawnAtTick = 0;
        state->m_killCount = 0;
        state->m_deathCount = 0;
        state->m_isMatchWinner = false;
        state->m_currentAmmo = AmmoTuning::MAGAZINE_SIZE;
        state->m_isReloading = false;
        state->m_isAiming = false;
        state->m_reloadCompleteAtTick = 0;
        state->m_nextFireAllowedTick = m_currentTick;
        GetPlayerMotionState(*object) = {};
        if (auto* collider = object->GetComponent<Collider3DComponent>())
        {
            collider->SetEnabled(true);
        }
#ifndef HK_SERVER_HEADLESS
        if (auto* renderer = object->GetComponent<RendererComponent>())
        {
            renderer->SetEnabled(true);
        }
#endif
    }

    // 前の試合の弾・未配信通知・巻き戻し履歴を消し、待機状態への切替後に引き継がないようにします。
    m_serverProjectiles.clear();
    m_events.clear();
    m_projectileTelemetry.clear();
    m_playerHistory.Clear();
    m_matchStartTick = m_currentTick;
    ++m_matchInputEpoch;
    m_isMatchStarted = false;
    m_isMatchEnded = false;
    m_isMatchPaused = false;
    return true;
}

/**
 * @brief 進行中の試合を一時停止または再開する関数です。
 * @details 進行中だけ停止状態を切り替え、再開時は停止中に進んだTick分だけ期限を延期し、入力世代を更新します。
 * @return 状態を変更できた場合はtrueを返します。
 */
bool Simulation::ToggleMatchPause(GameWorld& _world)
{
    if (!m_isMatchStarted || m_isMatchEnded)
    {
        return false;
    }

    // 再開時は停止中に進んだ通信Tick分だけ期限を延ばし、停止時間が試合やリロードの残り時間を減らさないようにします。
    if (m_isMatchPaused)
    {
        CompensatePausedTicks(_world);
        m_isMatchPaused = false;
    }
    else
    {
        m_matchPauseStartTick = m_currentTick;
        m_isMatchPaused = true;
    }
    // 切替前の入力を再開後に適用しないよう、受理する入力の世代を進めます。
    ++m_matchInputEpoch;
    return true;
}

// 現在の接続プレイヤー状態で試合を開始できるか確認する関数
// 未開始・未終了で、ClientIdとオブジェクトの登録が1件以上あるかを確認します。
bool Simulation::CanStartMatch() const
{
    return !m_isMatchStarted && !m_isMatchEnded && !m_playerObjects.empty();
}

// 試合タイマーが開始済みか確認する関数
// Snapshotに載せる試合開始フラグの現在値を返します。
bool Simulation::IsMatchStarted() const
{
    return m_isMatchStarted;
}

// 試合終了までの残り固定Tick数を取得する関数
// 開始Tickとの差から残り時間を求めます。停止中は停止開始Tickを使い、終了済みなら0を返します。
std::uint32_t Simulation::GetMatchRemainingTicks() const
{
    if (m_isMatchEnded)
    {
        return 0;
    }
    const std::uint32_t matchCurrentTick = GetMatchGameplayTick();
    if (!m_isMatchStarted || matchCurrentTick <= m_matchStartTick)
    {
        return MatchTuning::DURATION_TICKS;
    }
    const std::uint32_t elapsedTicks = matchCurrentTick - m_matchStartTick;
    // 符号なし整数の減算が折り返さないよう、時間切れを先に判定します。
    if (elapsedTicks >= MatchTuning::DURATION_TICKS)
    {
        return 0;
    }
    return MatchTuning::DURATION_TICKS - elapsedTicks;
}

// 試合時間が終了済みか確認する関数
// 時間切れ時に立てた試合終了フラグを返します。
bool Simulation::IsMatchEnded() const
{
    return m_isMatchEnded;
}

/**
 * @brief ゲームプレイ時間として扱う現在Tickを取得する関数です。
 * @details 停止中は停止開始Tick、それ以外は現在Tickを返し、送信用の残り時間計算に使います。
 * @return 一時停止中は開始時Tick、それ以外は現在の固定Tickを返します。
 */
std::uint32_t Simulation::GetMatchGameplayTick() const
{
    if (m_isMatchPaused)
    {
        return m_matchPauseStartTick;
    }
    return m_currentTick;
}

/**
 * @brief 試合進行が一時停止中か確認する関数です。
 * @details ゲーム更新を止めつつ通信同期を継続する、一時停止フラグを返します。
 * @return 一時停止中の場合はtrueを返します。
 */
bool Simulation::IsMatchPaused() const
{
    return m_isMatchPaused;
}

/**
 * @brief 現在受理するPlayerCommand入力世代を取得する関数です。
 * @details 開始・中止・停止切替で進めた世代番号を返し、古い状態で送られた入力の除外に使います。
 * @return 現在の入力世代を返します。
 */
std::uint8_t Simulation::GetMatchInputEpoch() const
{
    return m_matchInputEpoch;
}

/**
 * @brief 最新のWorldSnapshotを取得する関数です。
 * @details 直近の固定更新で構築したSnapshotを参照で返します。プレイヤー詳細の追加と送信はRuntime側が担当します。
 * @return 最新のWorldSnapshotへの参照を返します。
 */
const WorldSnapshot& Simulation::GetLatestSnapshot() const
{
    return m_latestSnapshot;
}

/**
 * @brief マップデータから静的フィールド衝突を構築する関数です。
 * @details マップデータを共有の静的衝突情報へ変換し、サーバー処理とクライアント予測の移動計算に使います。
 * @param[in] _mapData 構築元のマップデータです。
 */
void Simulation::LoadStaticField(const MapData& _mapData)
{
    m_staticFieldCollision.Build(_mapData);
}

/**
 * @brief 静的フィールド衝突を取得する関数です。
 * @details 読み込み済みの静的衝突情報を参照で返し、予測と再適用で同じ移動解決に使用します。
 * @return 静的フィールド衝突への読み取り専用参照を返します。
 */
const StaticFieldCollision& Simulation::GetStaticFieldCollision() const
{
    return m_staticFieldCollision;
}

/**
 * @brief サーバーが保持するプレイヤー位置履歴を取得する関数です。
 * @details ClientIdごとに記録した位置・向き・生存状態の履歴を読み取り専用で返します。
 * @return プレイヤー位置履歴への読み取り専用参照を返します。
 */
const PlayerHistory& Simulation::GetPlayerHistory() const
{
    return m_playerHistory;
}

// スポーン地点と復活待ち時間を設定する関数
// 地点一覧を保存して選択位置を先頭へ戻し、待ち時間は非負へ制限、不正な値は既定値へ戻します。
void Simulation::ConfigureGameplay(
    std::vector<SpawnPoint> _spawnPoints,
    float _respawnDelaySeconds)
{
    m_spawnPoints = std::move(_spawnPoints);
    m_nextSpawnIndex = 0;
    if (std::isfinite(_respawnDelaySeconds))
    {
        m_respawnDelaySeconds = (std::max)(_respawnDelaySeconds, 0.0f);
    }
    else
    {
        m_respawnDelaySeconds = 1.0f;
    }
}

// 未配信のシミュレーション通知を取り出す関数
// 弾生成・命中・ダメージ・撃破の通知一覧を出力へ移し、内部一覧を空にします。
void Simulation::ConsumeEvents(std::vector<SimulationEvent>& _events)
{
    _events = std::move(m_events);
    m_events.clear();
}

// 接続プレイヤーの生成位置を選ぶ関数
// 指定ClientIdを渡して、巡回順と安全確認を行うスポーン地点選択へ委譲します。
SpawnPoint Simulation::SelectSpawnPoint(const GameWorld& _world, ClientId _clientId)
{
    return TakeNextRespawnPoint(_world, _clientId);
}

/**
 * @brief クライアントが操作するGameObjectを登録する関数です。
 * @details 有効なClientIdとObjectIdを対応付け、未登録なら履歴補間に使うスポーン世代を1で作ります。
 * @param[in] _clientId 操作元のClientIdです。
 * @param[in] _objectId 操作対象のObjectIdです。
 */
void Simulation::RegisterPlayerObject(ClientId _clientId, ObjectId _objectId)
{
    if (!IsValidClientId(_clientId) || !IsValidObjectId(_objectId))
    {
        return;
    }

    m_playerObjects[_clientId] = _objectId;
    m_spawnEpochs.try_emplace(_clientId, 1U);
}

/**
 * @brief クライアントが操作するGameObjectの登録を解除する関数です。
 * @details 対象のID対応・スポーン世代・位置履歴・弾の計測結果をまとめて消します。
 * @param[in] _clientId 解除するClientIdです。
 */
void Simulation::UnregisterPlayerObject(ClientId _clientId)
{
    m_playerObjects.erase(_clientId);
    m_spawnEpochs.erase(_clientId);
    m_playerHistory.Forget(_clientId);
    m_projectileTelemetry.erase(_clientId);
}

/**
 * @brief クライアントが操作するGameObjectを検索する関数です。
 * @details ClientIdから操作対象を引き、未登録ならINVALID_OBJECT_IDを返します。
 * @param[in] _clientId 検索するClientIdです。
 * @return 登録済みならObjectId、未登録ならINVALID_OBJECT_IDを返します。
 */
ObjectId Simulation::FindPlayerObject(ClientId _clientId) const
{
    const auto it = m_playerObjects.find(_clientId);

    if (it == m_playerObjects.end())
    {
        return INVALID_OBJECT_ID;
    }

    return it->second;
}

// 受信入力を対応プレイヤーへ適用する関数
// ClientIdから生存中の対象を探し、照準とADSを更新して共有の移動計算を呼びます。
void Simulation::ApplyPlayerCommands(
    GameWorld& _world,
    std::span<const PlayerCommand> _commands,
    float _fixedDeltaTime)
{
    for (const PlayerCommand& command : _commands)
    {
        // ClientIdから操作対象を引き、対象が消えている場合や死亡中の入力は適用しません。
        GameObject* object = _world.FindObject(FindPlayerObject(command.m_clientId));

        if (object == nullptr)
        {
            continue;
        }

        PlayerState* playerState = GetPlayerState(*object);
        if (playerState != nullptr && playerState->m_lifeState != PLAYER_LIFE_STATE::ALIVE)
        {
            continue;
        }
        PlayerCommand movement = command;
        // 照準角度を入力へそろえ、リロード中のADSを抑止してから共通の移動計算へ渡します。
        if (playerState != nullptr)
        {
            playerState->m_aimYawDegrees = command.m_aimYawDegrees;
            playerState->m_aimPitchDegrees = command.m_aimPitchDegrees;
            movement.ResolveAim(playerState->m_isReloading, playerState->m_currentAmmo,
                m_isMatchStarted && !m_isMatchEnded);
            playerState->m_isAiming = movement.m_aim;
        }

        ApplyPlayerCommandToTransform(
            object->GetTransform(),
            GetPlayerMotionState(*object),
            movement,
            _fixedDeltaTime,
            &m_staticFieldCollision);
        if (playerState && GetPlayerMotionState(*object).m_isSprinting) playerState->m_isAiming = false;
    }
}

// 1入力分のプレイヤー移動をTransformへ適用する関数
// 入力からジャンプ・重力・水平移動を計算し、静的衝突で位置と接地を解決してYawを反映します。
void Simulation::ApplyPlayerCommandToTransform(
    Transform& _transform,
    PlayerMotionState& _motionState,
    const PlayerCommand& _command,
    float _fixedDeltaTime,
    const StaticFieldCollision* _staticFieldCollision)
{
    if (!std::isfinite(_fixedDeltaTime) || _fixedDeltaTime <= 0.0f)
    {
        return;
    }

    // スポーン直後の最初の入力でも接地ジャンプできるよう、初回だけ床を確認します。
    if (!_motionState.m_isInitialized)
    {
        if (_staticFieldCollision != nullptr)
        {
            const PlayerMovementCollisionResult groundProbe =
                _staticFieldCollision->ResolvePlayerMovementWithState(
                    _transform.m_position,
                    Vector3{});
            _transform.m_position = groundProbe.m_position;
            _motionState.m_isGrounded = groundProbe.m_isGrounded;
        }
        _motionState.m_isInitialized = true;
    }

    // 接地中だけジャンプ速度を与え、その後の重力加算には落下速度の下限を設けます。
    _motionState.m_isCrouching = _command.m_crouch
        || (_motionState.m_crouchStep > 0.0f && _staticFieldCollision
            && _staticFieldCollision->OverlapsStandingBody(_transform.m_position));
    // 目標姿勢と実際の高さを分け、入力を反転した場合も現在の段階から戻します。
    _motionState.m_crouchStep = std::clamp(
        _motionState.m_crouchStep + (_motionState.m_isCrouching ? 1.0f : -1.0f),
        0.0f, static_cast<float>(BattleProtocolContract::CrouchTicks));
    _motionState.m_isSprinting = !_motionState.m_isCrouching && _command.WantsSprint();
    Vector3 move{ _command.m_moveX, 0.0f, _command.m_moveZ };
    if (move.LengthSquared() > 1.0f) move.Normalize();
    if (_motionState.m_isGrounded && !_motionState.m_isCrouching
        && (_command.m_jump || (_motionState.m_isSprinting && _staticFieldCollision
            && _staticFieldCollision->CanVault(_transform.m_position, move))))
    {
        _motionState.m_verticalVelocity = PLAYER_JUMP_SPEED;
        _motionState.m_isGrounded = false;
    }

    _motionState.m_verticalVelocity = (std::max)(
        _motionState.m_verticalVelocity + GRAVITY_ACCELERATION * _fixedDeltaTime,
        PLAYER_TERMINAL_VELOCITY);

    // 入力方向と上下速度から1固定Tick分の移動量を作り、サーバー処理と予測で同じ計算を使います。
    float speed = PLAYER_MOVE_SPEED;
    if (_motionState.m_isCrouching) speed = static_cast<float>(BattleProtocolContract::CrouchSpeed);
    else if (_motionState.m_isSprinting) speed = static_cast<float>(BattleProtocolContract::SprintSpeed);
    else if (_command.m_aim) speed = static_cast<float>(BattleProtocolContract::AimSpeed);
    const float moveScale = speed * _fixedDeltaTime;
    const Vector3 displacement{
        move.x * moveScale,
        _motionState.m_verticalVelocity * _fixedDeltaTime,
        move.z * moveScale
    };
    if (_staticFieldCollision != nullptr)
    {
        // 静的マップとの衝突で位置と接地を解決し、床・天井へ向かう上下速度を止めます。
        const PlayerMovementCollisionResult movementResult =
            _staticFieldCollision->ResolvePlayerMovementWithState(
            _transform.m_position,
            displacement, _motionState.m_crouchStep);
        _transform.m_position = movementResult.m_position;
        _motionState.m_isGrounded = movementResult.m_isGrounded;
        if ((movementResult.m_isGrounded && _motionState.m_verticalVelocity < 0.0f)
            || (movementResult.m_isCeilingHit && _motionState.m_verticalVelocity > 0.0f))
        {
            _motionState.m_verticalVelocity = 0.0f;
        }
    }
    else
    {
        _transform.m_position += displacement;
        _motionState.m_isGrounded = false;
    }

    const float yawRadians = _command.m_aimYawDegrees * DEGREES_TO_RADIANS;
    _transform.m_rotation = Quaternion::CreateFromYawPitchRoll(yawRadians, 0.0f, 0.0f);
}

// ワールドの固定衝突処理を進める関数
// GameWorldが所有するCollisionSystemのFixedUpdateを呼び、接触状態を更新します。
void Simulation::UpdateCollision(GameWorld& _world, float _fixedDeltaTime)
{
    (void)_fixedDeltaTime;

    _world.CollisionSystem().FixedUpdate();
}

// 入力に対する射撃とリロードを判定する関数
// 生存状態・試合進行・残弾・発射間隔を確認し、受理した射撃だけ弾薬を減らして実弾を生成します。
void Simulation::UpdateShooting(GameWorld& _world, std::span<const PlayerCommand> _commands)
{
    // 期限に達したリロードを先に完了させ、発砲判定で最新の弾薬状態を使います。
    CompleteReloads(_world);
    if (!m_isMatchStarted || m_isMatchEnded)
    {
        return;
    }
    const std::uint32_t currentTick = m_currentTick;
    for (const PlayerCommand& command : _commands)
    {
        GameObject* attacker = _world.FindObject(FindPlayerObject(command.m_clientId));
        PlayerState* state = nullptr;
        if (attacker != nullptr)
        {
            state = GetPlayerState(*attacker);
        }
        if (attacker == nullptr
            || state == nullptr
            || state->m_lifeState != PLAYER_LIFE_STATE::ALIVE)
        {
            continue;
        }

        // 手動リロードを先に処理し、リロード中や射撃要求のない入力では弾を生成しません。
        if (command.m_reload && state->m_currentAmmo < AmmoTuning::MAGAZINE_SIZE
            && !state->m_isReloading)
        {
            StartReload(*state);
        }
        if (state->m_isReloading || !command.m_attack || GetPlayerMotionState(*attacker).m_isSprinting)
        {
            continue;
        }
        // 空の弾倉では自動リロードへ移り、弾がある場合も発射間隔を満たすまでは次弾を許可しません。
        if (state->m_currentAmmo == 0)
        {
            StartReload(*state);
            continue;
        }
        if (currentTick < state->m_nextFireAllowedTick)
        {
            continue;
        }
        // 射撃を受理した時点で次の許可Tickと弾薬を更新し、サーバーが命中を判定する実弾を生成します。
        state->m_nextFireAllowedTick = currentTick + FIRE_INTERVAL_TICKS;
        --state->m_currentAmmo;
        SpawnProjectile(_world, *attacker, command);
    }
}

// サーバーで実弾の移動と命中を確定する関数
// 静的マップと巻き戻したプレイヤー履歴を掃引判定し、近い命中へ通知・ダメージを適用して弾を除きます。
void Simulation::UpdateProjectiles(GameWorld& _world, float _fixedDeltaTime)
{
    if (!std::isfinite(_fixedDeltaTime) || _fixedDeltaTime <= 0.0f)
    {
        return;
    }

    // ConfigureGameCollisionRulesと重複しますが、単体テスト用Worldにも適用します。
    // プレイヤー同士の現在位置によるPlayerBullet衝突は無効にし、
    // 静的マップと履歴プレイヤーを別々に判定します。
    _world.CollisionSystem().SetLayerCollision(
        GameCollisionLayer::PlayerBullet,
        GameCollisionLayer::Player,
        false);

    for (auto projectileIt = m_serverProjectiles.begin();
         projectileIt != m_serverProjectiles.end();)
    {
        ServerProjectile& projectile = *projectileIt;
        if (!std::isfinite(projectile.m_speed)
            || !std::isfinite(projectile.m_remainingDistance)
            || projectile.m_speed <= 0.0f
            || projectile.m_remainingDistance <= 0.0f)
        {
            projectileIt = m_serverProjectiles.erase(projectileIt);
            continue;
        }

        // 今回の移動距離を残射程以内に制限し、静的マップと過去のプレイヤー位置を同じ区間で判定します。
        const float travelDistance = (std::min)(
            projectile.m_speed * _fixedDeltaTime,
            projectile.m_remainingDistance);
        GameObject* shooter = _world.FindObject(
            FindPlayerObject(projectile.m_shooterClientId));
        const RaycastHit3D mapHit = _world.CollisionSystem().Raycast(
            projectile.m_position,
            projectile.m_direction,
            travelDistance,
            GameCollisionLayer::PlayerBullet,
            shooter,
            nullptr,
            PROJECTILE_RADIUS);
        // 相手は弾ごとの履歴参照Tickで巻き戻し、射手自身を除いて太さ付きの命中判定を行います。
        const LagCompensationHit playerHit = LagCompensation::RaycastPlayers(
            projectile.m_position,
            projectile.m_direction,
            travelDistance,
            m_playerHistory,
            projectile.m_referenceTick,
            projectile.m_shooterClientId,
            PROJECTILE_RADIUS);

        // 壁と相手の両方に当たる場合は手前を採用し、壁越しのプレイヤーへダメージを与えないようにします。
        const bool mapIsCloser = mapHit.m_isHit
            && (!playerHit.m_isHit || mapHit.m_distance <= playerHit.m_distance);
        if (mapHit.m_isHit || playerHit.m_isHit)
        {
            Vector3 hitPosition;
            if (mapIsCloser)
            {
                hitPosition = mapHit.m_point;
            }
            else
            {
                hitPosition = playerHit.m_point;
            }
            m_projectileTelemetry[projectile.m_shooterClientId] = ProjectileTelemetry{
                true,
                playerHit.m_isHit && !mapIsCloser,
                projectile.m_rewindTicks};
            // 確定した命中位置と対象区分を通知へ積み、クライアントの表示弾を同じ位置で終了させます。
            SimulationEvent impactEvent{};
            impactEvent.m_type = SIMULATION_EVENT_TYPE::PROJECTILE_IMPACT;
            impactEvent.m_projectileObjectId = projectile.m_id;
            impactEvent.m_shooterClientId = projectile.m_shooterClientId;
            impactEvent.m_hitPosition = hitPosition;
            impactEvent.m_isPlayerHit = !mapIsCloser && playerHit.m_isHit;
            m_events.push_back(impactEvent);

            if (!mapIsCloser && playerHit.m_isHit && shooter != nullptr)
            {
                GameObject* target = _world.FindObject(
                    FindPlayerObject(playerHit.m_targetClientId));
                if (target != nullptr)
                {
                    ApplyPlayerDamage(*shooter, *target, hitPosition);
                }
            }

            projectileIt = m_serverProjectiles.erase(projectileIt);
            continue;
        }

        // 未命中なら弾と履歴参照時刻を1Tick進めます。残射程を使い切った弾は命中なしとして終了します。
        projectile.m_position += projectile.m_direction * travelDistance;
        projectile.m_remainingDistance -= travelDistance;
        ++projectile.m_referenceTick;
        if (projectile.m_remainingDistance <= 0.0f)
        {
            m_projectileTelemetry[projectile.m_shooterClientId] = ProjectileTelemetry{
                true,
                false,
                projectile.m_rewindTicks};
            projectileIt = m_serverProjectiles.erase(projectileIt);
        }
        else
        {
            ++projectileIt;
        }
    }
}

// 固定Tickごとの試合ルールを処理する関数
// 復活期限に達したプレイヤーを戻した後、試合時間と勝者を更新します。
void Simulation::UpdateGameRules(GameWorld& _world, float _fixedDeltaTime)
{
    (void)_fixedDeltaTime;
    RespawnDeadPlayers(_world);
    UpdateMatch(_world);
}

// 配信用の最新ワールド状態を構築する関数
// 一般オブジェクトのTransformを収集し、試合状態・入力世代・残りミリ秒をSnapshotへ保存します。
void Simulation::BuildSnapshot(const GameWorld& _world)
{
    m_latestSnapshot = BuildWorldSnapshot(_world, m_currentTick);
    m_latestSnapshot.m_isMatchStarted = m_isMatchStarted;
    m_latestSnapshot.m_isMatchEnded = m_isMatchEnded;
    m_latestSnapshot.m_isMatchPaused = m_isMatchPaused;
    m_latestSnapshot.m_matchInputEpoch = m_matchInputEpoch;
    const float remainingMilliseconds = static_cast<float>(GetMatchRemainingTicks())
        * m_fixedDeltaTime * 1000.0f;
    m_latestSnapshot.m_matchRemainingMilliseconds = static_cast<std::uint32_t>(
        (std::max)(remainingMilliseconds, 0.0f));
}

/**
 * @brief Snapshotと同じTickのプレイヤー位置履歴を記録する関数です。
 * @details 登録プレイヤーから現在Tickの位置・照準・スポーン世代・生存状態を取り出し、相手別履歴へ保存します。
 * @param[in] _world 記録対象のGameWorldです。
 */
void Simulation::RecordPlayerHistory(const GameWorld& _world)
{
    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        const GameObject* object = _world.FindObject(objectId);
        const PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (object == nullptr || state == nullptr)
        {
            continue;
        }

        // 現在Tickの位置・生存状態にスポーン世代を添え、復活前後の位置を混ぜずに巻き戻せる履歴として残します。
        std::uint32_t spawnEpoch = 1U;
        if (m_spawnEpochs.contains(clientId))
        {
            spawnEpoch = m_spawnEpochs.at(clientId);
        }
        m_playerHistory.Record(
            clientId,
            PlayerHistorySample{
                m_currentTick,
                object->GetTransform().m_position,
                state->m_aimYawDegrees,
                spawnEpoch,
                state->m_lifeState == PLAYER_LIFE_STATE::ALIVE,
                GetPlayerMotionState(*object).m_crouchStep
            });
    }
}

/**
 * @brief 一時停止中に経過したTick分だけゲームプレイ期限を延期する関数です。
 * @details 停止中のTick差を試合開始時刻・弾の履歴参照Tick・復活やリロードなどの有効期限へ加算します。
 * @param[in,out] _world 期限を持つプレイヤー状態を管理するGameWorldです。
 */
void Simulation::CompensatePausedTicks(GameWorld& _world)
{
    const std::uint32_t pausedTicks = m_currentTick - m_matchPauseStartTick;
    if (pausedTicks == 0)
    {
        return;
    }

    // 停止中も通信Tickは進むため、試合開始Tickと飛行中の弾が参照する履歴Tickを同じ量だけずらします。
    m_matchStartTick += pausedTicks;
    for (ServerProjectile& projectile : m_serverProjectiles)
    {
        projectile.m_referenceTick += pausedTicks;
    }
    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        (void)clientId;
        GameObject* object = _world.FindObject(objectId);
        PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (state == nullptr)
        {
            continue;
        }

        // 未設定の期限や停止前に終わった期限は維持し、停止時点で残っていた復活・リロード・発射の期限だけ延ばします。
        const auto postponeDeadline = [this, pausedTicks](std::uint32_t& _deadline)
        {
            if (_deadline != 0 && _deadline >= m_matchPauseStartTick)
            {
                _deadline += pausedTicks;
            }
        };
        postponeDeadline(state->m_respawnAtTick);
        postponeDeadline(state->m_reloadCompleteAtTick);
        postponeDeadline(state->m_nextFireAllowedTick);
    }
}

// サーバーで被弾ダメージを確定する関数
// 攻撃者と対象の生存を確認してHPを減らし、配信用のダメージ通知を作ります。HP0なら死亡処理へ進めます。
void Simulation::ApplyPlayerDamage(
    GameObject& _attacker,
    GameObject& _target,
    const Vector3& _hitPosition)
{
    PlayerState* attackerState = GetPlayerState(_attacker);
    PlayerState* targetState = GetPlayerState(_target);
    if (attackerState == nullptr || targetState == nullptr
        || attackerState->m_lifeState != PLAYER_LIFE_STATE::ALIVE
        || targetState->m_lifeState != PLAYER_LIFE_STATE::ALIVE)
    {
        return;
    }
    // HPが0を下回らないよう減算し、武器の設定ダメージではなく実際に減った量を求めます。
    const std::uint16_t previousHp = targetState->m_hp;
    if (targetState->m_hp > PROJECTILE_DAMAGE)
    {
        targetState->m_hp = static_cast<std::uint16_t>(targetState->m_hp - PROJECTILE_DAMAGE);
    }
    else
    {
        targetState->m_hp = 0;
    }
    const std::uint16_t appliedDamage = previousHp - targetState->m_hp;
    if (appliedDamage == 0)
    {
        return;
    }

    // 命中Tick・攻撃者・被害者・実ダメージを配信用通知へ保存し、HPが尽きた場合は撃破処理へ進めます。
    SimulationEvent damageEvent{};
    damageEvent.m_type = SIMULATION_EVENT_TYPE::DAMAGE_APPLIED;
    damageEvent.m_serverTick = m_currentTick;
    damageEvent.m_attackerClientId = attackerState->m_clientIdValue;
    damageEvent.m_victimClientId = targetState->m_clientIdValue;
    damageEvent.m_hitPosition = _hitPosition;
    damageEvent.m_damage = appliedDamage;
    m_events.push_back(damageEvent);

    if (targetState->m_hp == 0)
    {
        HandlePlayerDeath(_attacker, _target);
    }
}

// 撃破と復活予定を確定する関数
// 死亡・戦績・復活期限を更新し、配信用の撃破通知を積んで対象の移動・衝突・描画を停止します。
void Simulation::HandlePlayerDeath(GameObject& _attacker, GameObject& _target)
{
    PlayerState* attackerState = GetPlayerState(_attacker);
    PlayerState* targetState = GetPlayerState(_target);
    if (attackerState == nullptr || targetState == nullptr
        || targetState->m_lifeState != PLAYER_LIFE_STATE::ALIVE
        || targetState->m_hp != 0)
    {
        return;
    }
    targetState->m_lifeState = PLAYER_LIFE_STATE::DEAD;
    ++targetState->m_deathCount;
    if (&_attacker != &_target)
    {
        ++attackerState->m_killCount;
    }

    // 撃破者はここで確定するため、クライアントは受け取った値をそのまま表示します。
    SimulationEvent killEvent{};
    killEvent.m_type = SIMULATION_EVENT_TYPE::PLAYER_KILLED;
    killEvent.m_serverTick = m_currentTick;
    if (&_attacker != &_target)
    {
        killEvent.m_attackerClientId = attackerState->m_clientIdValue;
    }
    else
    {
        // 自滅では他プレイヤーを撃破者として通知しません。
        killEvent.m_attackerClientId = INVALID_CLIENT_ID;
    }
    killEvent.m_victimClientId = targetState->m_clientIdValue;
    m_events.push_back(killEvent);
    // 復活待ち秒数を切り上げてTick期限へ変換し、死亡中の射撃・リロード状態を解除します。
    const std::uint32_t delayTicks = static_cast<std::uint32_t>(
        std::ceil(m_respawnDelaySeconds / m_fixedDeltaTime));
    targetState->m_respawnAtTick = m_currentTick + delayTicks;
    targetState->m_nextFireAllowedTick = 0;
    targetState->m_isReloading = false;
    targetState->m_isAiming = false;
    targetState->m_reloadCompleteAtTick = 0;
    // 死亡した対象の運動を止め、復活まで衝突とサーバー側の描画を無効にします。
    GetPlayerMotionState(_target) = {};
    if (auto* collider = _target.GetComponent<Collider3DComponent>())
    {
        collider->SetEnabled(false);
    }
#ifndef HK_SERVER_HEADLESS
    if (auto* renderer = _target.GetComponent<RendererComponent>())
    {
        renderer->SetEnabled(false);
    }
#endif
}

// 発砲入力からサーバーの実弾を生成する関数
// 射手の履歴位置と照準から弾を作り、制限した申告遅延で判定基準Tickを設定して生成通知を積みます。
void Simulation::SpawnProjectile(
    GameWorld& _world,
    GameObject& _attacker,
    const PlayerCommand& _command)
{
    (void)_world;
    const Vector3 direction = PlayerPresentation::MakeAimDirection(
        _command.m_aimYawDegrees, _command.m_aimPitchDegrees);
    const Vector3 facingDirection = MakeFacingDirection(_command.m_aimYawDegrees);
    // 入力Tickがサーバー現在Tickを超えないよう制限し、その時刻の射手位置を履歴から取得します。
    std::uint32_t spawnTick = _command.m_tick;
    if (_command.m_tick > m_currentTick)
    {
        spawnTick = m_currentTick;
    }
    PlayerHistorySample shooterSample;
    const bool hasHistoricalPosition = m_playerHistory.SampleAt(
        _command.m_clientId,
        static_cast<double>(spawnTick),
        shooterSample);
    // 履歴がなければ現在位置を使い、視点の高さと前方オフセットを足して発射位置を決めます。
    Vector3 shooterPosition;
    if (hasHistoricalPosition)
    {
        shooterPosition = shooterSample.m_position;
    }
    else
    {
        shooterPosition = _attacker.GetTransform().m_position;
    }
    const Vector3 position = shooterPosition
        + Vector3{ 0.0f, PlayerPresentation::GetVisualViewOffset(PlayerBody::CrouchWeight(hasHistoricalPosition
            ? shooterSample.m_crouchStep : GetPlayerMotionState(_attacker).m_crouchStep)), 0.0f }
        + facingDirection * PlayerPresentation::FIRE_ORIGIN_FORWARD_OFFSET;
    const ObjectId projectileObjectId = m_nextProjectileObjectId++;
    if (m_nextProjectileObjectId == INVALID_OBJECT_ID)
    {
        m_nextProjectileObjectId = static_cast<ObjectId>(0x80000000U);
    }
    // 申告された表示遅延を上限内へ収め、相手の命中判定で参照する過去Tickを決めます。
    const float rewindTicks = LagCompensation::ClampRewindTicks(
        _command.m_viewDelayTicks,
        m_maxRewindTicks);
    // 長時間稼働時も小数Tickと毎Tickの加算を保持し、古い命中位置へ時刻が固定されるのを防ぎます。
    const double referenceTick = (std::max)(
        static_cast<double>(spawnTick) - rewindTicks,
        0.0);
    m_serverProjectiles.push_back(ServerProjectile{
        projectileObjectId,
        _command.m_clientId,
        position,
        direction,
        ProjectileTuning::SPEED,
        ProjectileTuning::MAX_DISTANCE,
        referenceTick,
        rewindTicks});
    // 実弾の生成とは別に位置・方向・生成Tickを通知へ積み、各クライアントで対応する表示弾を作れるようにします。
    m_events.push_back(SimulationEvent{
        SIMULATION_EVENT_TYPE::PROJECTILE_SPAWN,
        projectileObjectId,
        _command.m_clientId,
        spawnTick,
        position,
        direction,
        {}});
}

// 復活期限を過ぎたプレイヤーを戻す関数
// 選択した地点へ移してHP・弾薬・移動状態を初期化し、スポーン世代を進めて衝突と描画を再開します。
void Simulation::RespawnDeadPlayers(GameWorld& _world)
{
    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        GameObject* object = _world.FindObject(objectId);
        PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (object == nullptr || state == nullptr
            || state->m_lifeState != PLAYER_LIFE_STATE::DEAD
            || state->m_respawnAtTick == 0 || m_currentTick < state->m_respawnAtTick)
        {
            continue;
        }
        // 復活期限を満たす死亡者だけ、選択したスポーン地点へ正式姿勢と描画姿勢をそろえて戻します。
        const SpawnPoint spawnPoint = TakeNextRespawnPoint(_world, clientId);
        object->GetTransform().m_position = spawnPoint.m_position;
        object->GetTransform().m_rotation = Quaternion::CreateFromYawPitchRoll(
            spawnPoint.m_yawDegrees * DEGREES_TO_RADIANS, 0.0f, 0.0f);
        object->SetRenderTransform(object->GetTransform());
        // HP・弾薬・照準を復活時の値へ初期化し、以前のリロードや発射待ちを持ち越しません。
        state->m_hp = PlayerState::MAX_HP;
        state->m_lifeState = PLAYER_LIFE_STATE::ALIVE;
        state->m_respawnAtTick = 0;
        state->m_nextFireAllowedTick = m_currentTick;
        state->m_currentAmmo = AmmoTuning::MAGAZINE_SIZE;
        state->m_isReloading = false;
        state->m_isAiming = false;
        state->m_reloadCompleteAtTick = 0;
        state->m_aimYawDegrees = spawnPoint.m_yawDegrees;
        state->m_aimPitchDegrees = 0.0f;
        GetPlayerMotionState(*object) = {};
        // 復活前後を別の世代として記録し、離れた2地点の間を履歴補間しないようにします。
        ++m_spawnEpochs[clientId];
        if (auto* collider = object->GetComponent<Collider3DComponent>())
        {
            collider->SetEnabled(true);
        }
#ifndef HK_SERVER_HEADLESS
        if (auto* renderer = object->GetComponent<RendererComponent>())
        {
            renderer->SetEnabled(true);
        }
#endif
    }
}

// プレイヤーのリロードを開始する関数
// 生存中で弾倉が満杯でなくリロード中でもない場合に、完了Tickを設定してADSを解除します。
void Simulation::StartReload(PlayerState& _state)
{
    if (_state.m_lifeState != PLAYER_LIFE_STATE::ALIVE
        || _state.m_isReloading
        || _state.m_currentAmmo >= AmmoTuning::MAGAZINE_SIZE)
    {
        return;
    }
    _state.m_isReloading = true;
    _state.m_isAiming = false;
    _state.m_reloadCompleteAtTick = m_currentTick + AmmoTuning::RELOAD_DURATION_TICKS;
}

// 完了Tickへ到達したリロードを確定する関数
// 登録プレイヤーを走査し、完了Tickに達したリロードだけ弾倉を満タンにしてフラグと期限を消します。
void Simulation::CompleteReloads(GameWorld& _world)
{
    (void)_world;
    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        (void)clientId;
        GameObject* object = _world.FindObject(objectId);
        PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (state == nullptr || !state->m_isReloading
            || m_currentTick < state->m_reloadCompleteAtTick)
        {
            continue;
        }
        state->m_currentAmmo = AmmoTuning::MAGAZINE_SIZE;
        state->m_isReloading = false;
        state->m_reloadCompleteAtTick = 0;
    }
}

// 制限時間を進め、終了時に勝者を確定する関数
// 終了直前のTickで最多キル数を集計し、同数首位も含めて勝者フラグを設定して試合を終了します。
void Simulation::UpdateMatch(GameWorld& _world)
{
    if (!m_isMatchStarted || m_isMatchEnded
        || GetMatchRemainingTicks() > 1)
    {
        return;
    }

    // まず古い勝者フラグを消して最多キル数を集計し、次の走査で同数首位もまとめて勝者にします。
    std::uint16_t maximumKillCount = 0;
    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        (void)clientId;
        GameObject* object = _world.FindObject(objectId);
        PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (state != nullptr)
        {
            state->m_isMatchWinner = false;
            maximumKillCount = (std::max)(maximumKillCount, state->m_killCount);
        }
    }

    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        GameObject* object = _world.FindObject(objectId);
        PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (state != nullptr && state->m_killCount == maximumKillCount)
        {
            state->m_isMatchWinner = true;
        }
    }
    m_isMatchEnded = true;
}

// 巡回順で安全なスポーン地点を選ぶ関数
// 次候補から全地点の安全を確認し、見つかれば次の選択位置を進めます。全候補が塞がる場合は先頭候補を使います。
SpawnPoint Simulation::TakeNextRespawnPoint(const GameWorld& _world, ClientId _clientId)
{
    if (m_spawnPoints.empty())
    {
        return {};
    }
    const std::size_t firstIndex = m_nextSpawnIndex;
    for (std::size_t offset = 0; offset < m_spawnPoints.size(); ++offset)
    {
        const std::size_t index = (firstIndex + offset) % m_spawnPoints.size();
        if (IsRespawnPointSafe(_world, m_spawnPoints[index], _clientId))
        {
            m_nextSpawnIndex = (index + 1) % m_spawnPoints.size();
            return m_spawnPoints[index];
        }
    }
    m_nextSpawnIndex = (firstIndex + 1) % m_spawnPoints.size();
    return m_spawnPoints[firstIndex];
}

// スポーン地点が他プレイヤーや壁と重ならないか調べる関数
// 復活対象以外の生存プレイヤーとの重なりと、静的衝突による水平方向の押し戻し量を確認します。
bool Simulation::IsRespawnPointSafe(
    const GameWorld& _world,
    const SpawnPoint& _spawnPoint,
    ClientId _respawningClientId) const
{
    // 復活する本人と死亡者を除き、生存プレイヤーの体と候補地点の重なりを確認します。
    for (const auto& [clientId, objectId] : m_playerObjects)
    {
        if (clientId == _respawningClientId)
        {
            continue;
        }
        const GameObject* object = _world.FindObject(objectId);
        const PlayerState* state = nullptr;
        if (object != nullptr)
        {
            state = GetPlayerState(*object);
        }
        if (object == nullptr || state == nullptr || state->m_lifeState != PLAYER_LIFE_STATE::ALIVE)
        {
            continue;
        }
        const Vector3& position = object->GetTransform().m_position;
        if (std::abs(_spawnPoint.m_position.x - position.x) < PlayerBody::GetRadius() * 2.0f
            && std::abs(_spawnPoint.m_position.y - position.y) < PlayerBody::GetHalfHeight() * 2.0f
            && std::abs(_spawnPoint.m_position.z - position.z) < PlayerBody::GetRadius() * 2.0f)
        {
            return false;
        }
    }
    // 移動量0で静的衝突を解き、水平方向に押し出される地点は壁へ埋まる候補として除外します。
    const PlayerMovementCollisionResult resolved =
        m_staticFieldCollision.ResolvePlayerMovementWithState(_spawnPoint.m_position, Vector3{});
    return std::abs(resolved.m_position.x - _spawnPoint.m_position.x) <= RESPAWN_POSITION_EPSILON
        && std::abs(resolved.m_position.z - _spawnPoint.m_position.z) <= RESPAWN_POSITION_EPSILON;
}

