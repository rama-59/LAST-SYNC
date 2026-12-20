#pragma once

#include "HKGameShared/World/PlayerState.h"

#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "01-Core/ClientId.h"
#include "01-Core/ObjectId.h"
#include "HKGameShared/Input/PlayerCommand.h"
#include "HKGameShared/Physics/StaticFieldCollision.h"
#include "ServerProjectile.h"
#include "PlayerHistory.h"
#include "WorldSnapshot.h"
#include "SpawnPoint.h"

class GameWorld;
class GameObject;
struct MapData;


enum class SIMULATION_EVENT_TYPE
{
    PROJECTILE_SPAWN,
    PROJECTILE_IMPACT,
    DAMAGE_APPLIED,
    PLAYER_KILLED,
};

struct SimulationEvent
{
    SIMULATION_EVENT_TYPE m_type = SIMULATION_EVENT_TYPE::PROJECTILE_SPAWN;
    ObjectId m_projectileObjectId = INVALID_OBJECT_ID;
    ClientId m_shooterClientId = INVALID_CLIENT_ID;
    std::uint32_t m_spawnTick = 0;
    Vector3 m_position{};
    Vector3 m_direction{};
    Vector3 m_hitPosition{};
    std::uint32_t m_serverTick = 0;
    ClientId m_attackerClientId = INVALID_CLIENT_ID;
    ClientId m_victimClientId = INVALID_CLIENT_ID;
    std::uint16_t m_damage = 0;
    bool m_isPlayerHit = false; //!< ProjectileImpactがプレイヤーへの命中ならtrueです。
};

/**
 * @brief クライアントが発射した直近のサーバー弾結果です。
 */
struct ProjectileTelemetry
{
    bool m_hasResult = false; //!< 命中または飛翔終了の結果が存在する場合はtrueです。
    bool m_wasPlayerHit = false; //!< 直近の弾が履歴プレイヤーへ命中した場合はtrueです。
    float m_appliedRewindTicks = 0.0f; //!< 直近の弾に適用した巻き戻しTick数です。
};

/**
 * @brief ゲームの固定シミュレーション進行を管理するクラスです。
 */
class Simulation
{
public:
    static constexpr float PLAYER_MOVE_SPEED = 5.0f; //!< PlayerCommandの移動入力に掛ける移動速度です。
    static constexpr float GRAVITY_ACCELERATION = -9.81f; //!< プレイヤーへ加える重力加速度です。
    static constexpr float PLAYER_JUMP_SPEED = 5.5f; //!< ジャンプ開始時の上向き速度です。
    static constexpr float PLAYER_TERMINAL_VELOCITY = -50.0f; //!< 落下速度の下限です。

public:
    /**
     * @brief Simulationを生成します。
     */
    Simulation() = default;

    /**
     * @brief Simulationを破棄します。
     */
    ~Simulation() = default;

    /**
     * @brief GameWorldを固定時間で1ティック進行します。
     * @details 移動・衝突・射撃・ルールを更新して履歴とSnapshotを作ります。一時停止中も同期用Tickと履歴は進めます。
     * @param[in,out] _world 更新するゲームワールドです。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     * @param[in] _commands このティックで適用するPlayerCommand一覧です。
     */
    void FixedTick(
        GameWorld& _world,
        float _fixedDeltaTime,
        std::span<const PlayerCommand> _commands = {});

    /**
     * @brief クライアントが操作するGameObjectを登録します。
     * @details 有効なClientIdとObjectIdを対応付け、未登録なら履歴補間に使うスポーン世代を1で作ります。
     * @param[in] _clientId 操作元のClientIdです。
     * @param[in] _objectId 操作対象のObjectIdです。
     */
    void RegisterPlayerObject(ClientId _clientId, ObjectId _objectId);

    /**
     * @brief クライアントが操作するGameObjectの登録を解除します。
     * @details 対象のID対応・スポーン世代・位置履歴・弾の計測結果をまとめて消します。
     * @param[in] _clientId 解除するClientIdです。
     */
    void UnregisterPlayerObject(ClientId _clientId);

    /**
     * @brief クライアントが操作するGameObjectを検索します。
     * @details ClientIdから操作対象を引き、未登録ならINVALID_OBJECT_IDを返します。
     * @param[in] _clientId 検索するClientIdです。
     * @return 登録済みならObjectId、未登録ならINVALID_OBJECT_IDを返します。
     */
    ObjectId FindPlayerObject(ClientId _clientId) const;

    /**
     * @brief 現在のシミュレーションティックを取得します。
     * @details 固定更新ごとに増える同期用Tickを返します。ゲームの一時停止中も増加します。
     * @return 現在のティック数を返します。
     */
    std::uint32_t GetCurrentTick() const;

    /**
     * @brief 待機中の試合をサーバー操作で開始します。
     * @details 登録プレイヤーの戦績・弾薬を初期化して開始Tickを保存し、入力世代を進めて試合を開始状態へ移します。
     * @param[in,out] _world 開始時のプレイヤー状態を初期化するGameWorldです。
     * @return 開始できた場合はtrueを返します。
     */
    bool StartMatch(GameWorld& _world);

    /**
     * @brief 進行中または終了済みの試合を待機状態へ戻します。
     * @details プレイヤーの生存・弾薬状態を戻し、弾・通知・位置履歴を消去して入力世代を進め、待機状態へ移します。
     * @param[in,out] _world 初期化するプレイヤー状態を持つGameWorldです。
     * @return 中止できた場合はtrueを返します。
     */
    bool CancelMatch(GameWorld& _world);

    /**
     * @brief 進行中の試合を一時停止または再開します。
     * @details 進行中だけ停止状態を切り替え、再開時は停止中に進んだTick分だけ期限を延期し、入力世代を更新します。
     * @param[in,out] _world 一時停止中の期限を補正するGameWorldです。
     * @return 状態を変更できた場合はtrueを返します。
     */
    bool ToggleMatchPause(GameWorld& _world);

    /**
     * @brief 現在の接続プレイヤー状態で試合を開始できるか確認します。
     * @details 未開始・未終了で、ClientIdとオブジェクトの登録が1件以上あるかを確認します。
     * @return 1人以上登録済みで未開始の場合はtrueを返します。
     */
    bool CanStartMatch() const;

    /**
     * @brief 試合タイマーが開始済みか確認します。
     * @details Snapshotに載せる試合開始フラグの現在値を返します。
     * @return 開始済みの場合はtrueを返します。
     */
    bool IsMatchStarted() const;

    /**
     * @brief 試合終了までの残り固定Tick数を取得します。
     * @details 開始Tickとの差から残り時間を求めます。停止中は停止開始Tickを使い、終了済みなら0を返します。
     * @return 試合開始前は全試合時間、終了後は0を返します。
     */
    std::uint32_t GetMatchRemainingTicks() const;

    /**
     * @brief ゲームプレイ時間として扱う現在Tickを取得します。
     * @details 停止中は停止開始Tick、それ以外は現在Tickを返し、送信用の残り時間計算に使います。
     * @return 一時停止中は開始時Tick、それ以外は現在の固定Tickを返します。
     */
    std::uint32_t GetMatchGameplayTick() const;

    /**
     * @brief 試合時間が終了済みか確認します。
     * @details 時間切れ時に立てた試合終了フラグを返します。
     * @return 試合終了済みの場合はtrueを返します。
     */
    bool IsMatchEnded() const;

    /**
     * @brief 試合進行が一時停止中か確認します。
     * @details ゲーム更新を止めつつ通信同期を継続する、一時停止フラグを返します。
     * @return 一時停止中の場合はtrueを返します。
     */
    bool IsMatchPaused() const;

    /**
     * @brief 現在受理するPlayerCommand入力世代を取得します。
     * @details 開始・中止・停止切替で進めた世代番号を返し、古い状態で送られた入力の除外に使います。
     * @return 現在の入力世代を返します。
     */
    std::uint8_t GetMatchInputEpoch() const;

    /**
     * @brief 最新のWorldSnapshotを取得します。
     * @details 直近の固定更新で構築したSnapshotを参照で返します。プレイヤー詳細の追加と送信はRuntime側が担当します。
     * @return 最新のWorldSnapshotへの参照を返します。
     */
    const WorldSnapshot& GetLatestSnapshot() const;

    /**
     * @brief マップデータからサーバー・クライアント共通の静的フィールド衝突を構築します。
     * @details マップデータを共有の静的衝突情報へ変換し、サーバー処理とクライアント予測の移動計算に使います。
     * @param[in] _mapData 構築元のマップデータです。
     */
    void LoadStaticField(const MapData& _mapData);

    /**
     * @brief 静的フィールド衝突を取得します。
     * @details 読み込み済みの静的衝突情報を参照で返し、予測と再適用で同じ移動解決に使用します。
     * @return 静的フィールド衝突への読み取り専用参照を返します。
     */
    const StaticFieldCollision& GetStaticFieldCollision() const;

    /**
     * @brief サーバーが保持するプレイヤー位置履歴を取得します。
     * @details ClientIdごとに記録した位置・向き・生存状態の履歴を読み取り専用で返します。
     * @return プレイヤー位置履歴への読み取り専用参照を返します。
     */
    const PlayerHistory& GetPlayerHistory() const;

    /**
     * @brief サーバーが許可する最大巻き戻しTick数を設定します。
     * @details 有限かつ0以上の値だけを保存し、発砲入力の申告遅延を制限する際に使います。
     * @param[in] _maxRewindTicks 許可する最大巻き戻しTick数です。
     */
    void SetMaxRewindTicks(float _maxRewindTicks);

    /**
     * @brief 現在飛翔中のサーバー弾数を取得します。
     * @details 命中・射程切れで削除されていない実弾の一覧サイズを返します。
     * @return 飛翔中のServerProjectile数を返します。
     */
    std::size_t GetServerProjectileCount() const;

    /**
     * @brief 現在飛翔中のサーバー弾一覧を取得します。
     * @details 各弾の位置・残射程・巻き戻し基準Tickを保持する配列を読み取り専用参照で返します。
     * @return ServerProjectile一覧への読み取り専用参照を返します。
     */
    const std::vector<ServerProjectile>& GetServerProjectiles() const;

    /**
     * @brief クライアント別の直近サーバー弾結果を取得します。
     * @details ClientIdごとに保存した命中結果と適用巻き戻し量の対応表を参照で返します。
     * @return 弾テレメトリ一覧への読み取り専用参照を返します。
     */
    const std::unordered_map<ClientId, ProjectileTelemetry>&
    GetProjectileTelemetry() const;

    /**
     * @brief CombatとRespawnに必要なSimulation設定を登録します。
     * @details 地点一覧を保存して選択位置を先頭へ戻し、待ち時間は非負へ制限、不正な値は既定値へ戻します。
     * @param[in] _spawnPoints 使用する復活地点一覧です。
     * @param[in] _respawnDelaySeconds 死亡から復活までの秒数です。
     */
    void ConfigureGameplay(
        std::vector<SpawnPoint> _spawnPoints,
        float _respawnDelaySeconds);

    /**
     * @brief 固定Tick中に発生したGameplayイベントを取得して空にします。
     * @details 弾生成・命中・ダメージ・撃破の通知一覧を出力へ移し、内部一覧を空にします。
     * @param[out] _events イベントの出力先です。
     */
    void ConsumeEvents(std::vector<SimulationEvent>& _events);

    /**
     * @brief プレイヤー用の安全なスポーン地点を選択します。
     * @details 指定ClientIdを渡して、巡回順と安全確認を行うスポーン地点選択へ委譲します。
     * @param[in] _world 判定対象のGameWorldです。
     * @param[in] _clientId 復活するClientIdです。
     * @return 選択したスポーン地点です。
     */
    SpawnPoint SelectSpawnPoint(const GameWorld& _world, ClientId _clientId);

    /**
     * @brief 1入力分のプレイヤー移動をTransformへ適用します。
     * @details 入力からジャンプ・重力・水平移動を計算し、静的衝突で位置と接地を解決してYawを反映します。
     * @param[in,out] _transform 移動を反映するTransformです。
     * @param[in,out] _motionState 更新するプレイヤー物理状態です。
     * @param[in] _command 適用するプレイヤー入力です。
     * @param[in] _fixedDeltaTime 1固定更新の経過時間です。
     * @param[in] _staticFieldCollision 使用する静的フィールド衝突です。nullptrなら衝突を適用しません。
     * @note サーバーSimulationとクライアント予測で同じ移動計算を共有します。
     */
    static void ApplyPlayerCommandToTransform(
        Transform& _transform,
        PlayerMotionState& _motionState,
        const PlayerCommand& _command,
        float _fixedDeltaTime,
        const StaticFieldCollision* _staticFieldCollision = nullptr);

private:
    /**
     * @brief 入力コマンドをSimulationへ適用します。
     * @details ClientIdから生存中の対象を探し、照準とADSを更新して共有の移動計算を呼びます。
     * @param[in,out] _world 更新対象のGameWorldです。
     * @param[in] _commands このティックで適用するPlayerCommand一覧です。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     */
    void ApplyPlayerCommands(
        GameWorld& _world,
        std::span<const PlayerCommand> _commands,
        float _fixedDeltaTime);

    /**
     * @brief 衝突判定を実行します。
     * @details GameWorldが所有するCollisionSystemのFixedUpdateを呼び、接触状態を更新します。
     * @param[in,out] _world 更新対象のGameWorldです。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     */
    void UpdateCollision(GameWorld& _world, float _fixedDeltaTime);

    /**
     * @brief 射撃判定を実行します。
     * @details 生存状態・試合進行・残弾・発射間隔を確認し、受理した射撃だけ弾薬を減らして実弾を生成します。
     * @param[in,out] _world 更新対象のGameWorldです。
     * @param[in] _commands このTickに適用するプレイヤーコマンドです。
     */
    void UpdateShooting(GameWorld& _world, std::span<const PlayerCommand> _commands);

    /**
     * @brief Projectileを固定Tickで更新します。
     * @details 静的マップと巻き戻したプレイヤー履歴を掃引判定し、近い命中へ通知・ダメージを適用して弾を除きます。
     * @param[in,out] _world 更新対象のGameWorldです。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     */
    void UpdateProjectiles(GameWorld& _world, float _fixedDeltaTime);

    /**
     * @brief ゲームルールを更新します。
     * @details 復活期限に達したプレイヤーを戻した後、試合時間と勝者を更新します。
     * @param[in,out] _world 更新対象のGameWorldです。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     */
    void UpdateGameRules(GameWorld& _world, float _fixedDeltaTime);

    /**
     * @brief プレイヤーへサーバー確定ダメージを適用します。
     * @details 攻撃者と対象の生存を確認してHPを減らし、配信用のダメージ通知を作ります。HP0なら死亡処理へ進めます。
     * @param[in,out] _attacker 攻撃したプレイヤーです。
     * @param[in,out] _target ダメージを受けるプレイヤーです。
     */
    void ApplyPlayerDamage(
        GameObject& _attacker,
        GameObject& _target,
        const Vector3& _hitPosition);

    /**
     * @brief HPが0になったプレイヤーの死亡状態を確定します。
     * @details 死亡・戦績・復活期限を更新し、配信用の撃破通知を積んで対象の移動・衝突・描画を停止します。
     * @param[in,out] _attacker 攻撃したプレイヤーです。
     * @param[in,out] _target 死亡するプレイヤーです。
     */
    void HandlePlayerDeath(GameObject& _attacker, GameObject& _target);

    /**
     * @brief 復活予定Tickへ到達したプレイヤーを復活させます。
     * @details 選択した地点へ移してHP・弾薬・移動状態を初期化し、スポーン世代を進めて衝突と描画を再開します。
     * @param[in,out] _world 更新対象のGameWorldです。
     */
    void RespawnDeadPlayers(GameWorld& _world);

    /**
     * @brief プレイヤーのリロードを開始します。
     * @details 生存中で弾倉が満杯でなくリロード中でもない場合に、完了Tickを設定してADSを解除します。
     * @param[in,out] _state 更新するプレイヤー状態です。
     */
    void StartReload(PlayerState& _state);

    /**
     * @brief 完了Tickへ到達したリロードを確定します。
     * @details 登録プレイヤーを走査し、完了Tickに達したリロードだけ弾倉を満タンにしてフラグと期限を消します。
     * @param[in,out] _world 更新対象のGameWorldです。
     */
    void CompleteReloads(GameWorld& _world);

    /**
     * @brief 制限時間を進め、終了時に勝者を確定します。
     * @details 終了直前のTickで最多キル数を集計し、同数首位も含めて勝者フラグを設定して試合を終了します。
     * @param[in,out] _world 更新対象のGameWorldです。
     */
    void UpdateMatch(GameWorld& _world);

    /**
     * @brief 次に利用できる安全な復活地点を取得します。
     * @details 次候補から全地点の安全を確認し、見つかれば次の選択位置を進めます。全候補が塞がる場合は先頭候補を使います。
     * @param[in] _world 判定対象のGameWorldです。
     * @param[in] _clientId 復活するClientIdです。
     * @return 選択した復活地点です。
     */
    SpawnPoint TakeNextRespawnPoint(const GameWorld& _world, ClientId _clientId);

    /**
     * @brief 復活地点が他の生存プレイヤーと重ならないか確認します。
     * @details 復活対象以外の生存プレイヤーとの重なりと、静的衝突による水平方向の押し戻し量を確認します。
     * @param[in] _world 判定対象のGameWorldです。
     * @param[in] _spawnPoint 判定する復活地点です。
     * @param[in] _respawningClientId 復活するClientIdです。
     * @return 利用可能な場合はtrueを返します。
     */
    bool IsRespawnPointSafe(
        const GameWorld& _world,
        const SpawnPoint& _spawnPoint,
        ClientId _respawningClientId) const;
    // 発砲入力からサーバーの実弾を生成する関数
    // 射手の履歴位置と照準から弾を作り、制限した申告遅延で判定基準Tickを設定して生成通知を積みます。
    void SpawnProjectile(GameWorld& _world, GameObject& _attacker, const PlayerCommand& _command);

    /**
     * @brief Snapshot生成処理を実行します。
     * @details 一般オブジェクトのTransformを収集し、試合状態・入力世代・残りミリ秒をSnapshotへ保存します。
     * @param[in] _world Snapshot生成対象のGameWorldです。
     */
    void BuildSnapshot(const GameWorld& _world);

    /**
     * @brief Snapshotと同じTickのプレイヤー位置履歴を記録します。
     * @details 登録プレイヤーから現在Tickの位置・照準・スポーン世代・生存状態を取り出し、相手別履歴へ保存します。
     * @param[in] _world 記録対象のGameWorldです。
     */
    void RecordPlayerHistory(const GameWorld& _world);

    /**
     * @brief 一時停止中に経過したTick分だけゲームプレイ期限を延期します。
     * @details 停止中のTick差を試合開始時刻・弾の履歴参照Tick・復活やリロードなどの有効期限へ加算します。
     * @param[in,out] _world 期限を持つプレイヤー状態を管理するGameWorldです。
     */
    void CompensatePausedTicks(GameWorld& _world);

private:
    std::uint32_t m_currentTick = 0;
    WorldSnapshot m_latestSnapshot;
    std::unordered_map<ClientId, ObjectId> m_playerObjects; //!< ClientIdごとの操作対象GameObjectです。
    std::unordered_map<ClientId, std::uint32_t> m_spawnEpochs; //!< ClientIdごとのリスポーン世代です。
    PlayerHistory m_playerHistory; //!< 巻き戻し判定に使用するプレイヤー位置履歴です。
    StaticFieldCollision m_staticFieldCollision; //!< サーバーとクライアント予測で共有する静的フィールド衝突です。
    std::vector<SpawnPoint> m_spawnPoints;
    std::size_t m_nextSpawnIndex = 0;
    float m_respawnDelaySeconds = 1.0f;
    float m_fixedDeltaTime = 1.0f / 60.0f;
    std::uint32_t m_matchStartTick = 0; //!< 最初のプレイヤー登録時の固定Tickです。
    bool m_isMatchStarted = false; //!< 試合タイマーが開始済みの場合はtrueです。
    bool m_isMatchEnded = false; //!< 勝者確定まで完了している場合はtrueです。
    bool m_isMatchPaused = false; //!< 試合進行を一時停止中の場合はtrueです。
    std::uint32_t m_matchPauseStartTick = 0; //!< 一時停止を開始したサーバーTickです。
    std::uint8_t m_matchInputEpoch = 0; //!< 試合制御操作ごとに増加する入力世代です。
    std::vector<SimulationEvent> m_events;
    std::vector<ServerProjectile> m_serverProjectiles;
    std::unordered_map<ClientId, ProjectileTelemetry> m_projectileTelemetry;
    float m_maxRewindTicks = 15.0f; //!< サーバーが許可する最大巻き戻しTick数です。
    ObjectId m_nextProjectileObjectId = static_cast<ObjectId>(0x80000000U);
};
