#pragma once
#include "HKClientRuntime/Presentation/Effects/ShotTraceEffects.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

#include "03-Math/Vector.h"
#include "HKGameShared/World/Map/MapData.h"
#include "02-Debug/DebugGuiSystem.h"
#include "HKClientRuntime/Diagnostics/DebugUi/ClientDebugGui.h"
#include "06-World/GameWorld.h"
#include "HKClientRuntime/Network/Replication/Prediction/LocalPlayerPrediction.h"
#include "HKGameShared/World/Simulation.h"
#include "HKClientRuntime/Network/Replication/Snapshot/SnapshotApplier.h"
#include "HKGameShared/Network/SnapshotStream.h"
#include "HKGameShared/Network/DeltaSnapshotStream.h"
#include "HKGameShared/Network/ScoreboardStream.h"
#include "HKGameShared/Network/MatchStatus.h"
#include "08-Platform/WindowSystem.h"
#include "10-Resource/ClipAttachmentStore.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerActionQueue.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"
#include "07-Application/EngineRuntime.h"
#include "13-Render/RenderSystem.h"
#include "13-Render/AnimationSystem.h"
#include "HKClientRuntime/Application/Runtime/ClientAutoInput.h"
#include "HKClientRuntime/Application/Settings/ClientOptions.h"
#include "HKClientRuntime/Application/Settings/ClientSettings.h"
#include "HKClientRuntime/Presentation/Audio/ClientAudio.h"
#include "HKClientRuntime/Presentation/UI/Hud/HudSystem.h"
#include "HKClientRuntime/Presentation/UI/Hud/NametagVisibility.h"
#include "HKClientRuntime/Presentation/Visibility/WallOcclusion.h"
#include "HKClientRuntime/Presentation/UI/Rendering/UiTextureCache.h"
#include "HKClientRuntime/Network/Connection/ClientConnection.h"
#include "HKClientRuntime/Network/Lobby/LobbyClient.h"
#include "HKClientRuntime/Network/Lobby/MatchRejoinStore.h"
#include "HKClientRuntime/Network/Lobby/ReplayHistory.h"
#include "MatchReplay.h"
#include "HKClientRuntime/Presentation/UI/Frontend/LobbyView.h"
#include "12-Network/INetworkTransport.h"

struct DamageAppliedMessage;
struct PlayerKilledMessage;
class ModelRendererComponent;
class ClientProfileStore;

/**
 * @brief クライアントが現在受け付ける入力の用途です。
 */
enum class CLIENT_INPUT_MODE : std::uint8_t
{
    GAMEPLAY = 0, //!< Player操作とカーソル視点操作を受け付けます。
    DEAD = 1, //!< 死亡中のカーソル視点操作だけを受け付けます。
    MENU = 2, //!< 将来のメニューUIがカーソル入力を使用します。
};

/** @brief HKClient用の画面遷移状態です。 */
enum class CLIENT_FRONTEND_SCENE : std::uint8_t
{
    TITLE = 0, //!< タイトル画面です。
    LOBBY = 1, //!< 接続先を表示して参加を待つロビー画面です。
    GAME = 2, //!< 接続後の試合画面です。
};

/** @brief 試合Snapshotから導出したゲーム画面内の進行状態です。 */
enum class CLIENT_GAME_PHASE : std::uint8_t
{
    WAITING = 0, //!< 接続または試合開始を待っています。
    PLAYING = 1, //!< 試合を操作中です。
    RESULTS = 2, //!< 試合結果を表示中です。
};

/**
 * @brief クライアント側の入力、更新、描画入口を管理するRuntimeです。
 */
class ClientRuntime final : public EngineRuntime
{
    // The integration harness steps real frontend frames on one thread without
    // exposing mutable runtime state through the game-facing API.
    friend struct ClientRuntimeLobbyTest;
public:
    /**
     * @brief 通信Transportの所有権を受け取り、クライアントRuntimeを生成します。
     * @details Transportの所有権とヘッドレス指定・確認用シナリオ・マップパスを保存し、後続の初期化に備えます。
     * @param[in] _transport Runtimeが所有する通信Transportです。
     * @param[in] _isHeadless ウィンドウとDebugGuiを初期化しない場合はtrueです。
     */
    explicit ClientRuntime(
        std::unique_ptr<INetworkTransport> _transport,
        bool _isHeadless = false,
        std::string _scenarioName = {},
        std::string _scenarioExpectedResult = {},
        std::string _mapFilePath = {});

    /**
     * @brief GameWorldを取得します。
     * @return GameWorldへの参照を返します。
     */
    GameWorld& GetWorld();

    /**
     * @brief GameWorldを読み取り専用で取得します。
     * @return GameWorldへの読み取り専用参照を返します。
     */
    const GameWorld& GetWorld() const;

    /**
     * @brief Simulationを取得します。
     * @return Simulationへの参照を返します。
     */
    Simulation& GetSimulation();

    /**
     * @brief Simulationを読み取り専用で取得します。
     * @return Simulationへの読み取り専用参照を返します。
     */
    const Simulation& GetSimulation() const;

    /**
     * @brief SnapshotApplierを読み取り専用で取得します。
     * @details クライアントが保持するSnapshotApplierを読み取り専用参照で返します。
     * @return SnapshotApplierへの読み取り専用参照を返します。
     */
    const SnapshotApplier& GetSnapshotApplier() const;

    /**
     * @brief 他プレイヤーの補間遅延を通信状態に合わせて自動調整するかを設定します。
     * @param[in] _isEnabled 自動調整する場合はtrue、サーバー設定の固定遅延を使う場合はfalseです。
     */
    void SetAdaptiveInterpolationEnabled(bool _isEnabled);
    bool IsInterestRangeVisible() const;
    void SetInterestRangeVisible(bool _isVisible);
    float GetInterestRadius() const;
    Vector3 GetInterestCenter() const;
    float GetInterestHysteresis() const;
    const std::vector<PlayerScore>& GetPlayerScores() const;
    // 検証済みのルール・チーム・リング表示値を取得します。
    const MatchStatus& GetMatchStatus() const { return m_matchStatus; }
    /** @brief 実際にカメラが追従中の観戦対象IDを返します。 */
    ClientId GetSpectatedClientId() const { return m_spectatedClientId; }
    /** @brief 地図の中心に使う観戦対象の描画オブジェクトを返します。 */
    const GameObject* GetSpectatedPlayerObject() const { return m_world.FindObject(m_spectatedObjectId); }
    // 確定した終了Snapshot以降のチーム得点が同点の場合だけ引き分けを返します。
    bool IsTeamMatchDraw() const
    {
        return m_isMatchEnded && m_localPlayerSnapshot && m_localPlayerSnapshot->m_isMatchWinner &&
            m_matchStatus.mode >= 1 && m_matchStatus.mode <= 4 &&
            static_cast<std::int32_t>(m_matchStatus.tick - m_snapshotApplier.GetNewestSnapshotTick()) >= 0 &&
            m_matchStatus.teamScores[0] == m_matchStatus.teamScores[1];
    }

    /** @brief サーバー確定の表示名を取得します。 @param[in] _clientId 対象の参加者です。 @return 未受信・非表示対象なら空です。 */
    std::string_view GetPlayerDisplayName(ClientId _clientId) const;
    /** @brief 名前表示用の静的遮蔽物を取得します。 @return 現在のマップの遮蔽判定です。 */
    const NametagOcclusion& GetNametagOcclusion() const;

    /**
     * @brief RenderSystemを取得します。
     * @return RenderSystemへの参照を返します。
     */
    RenderSystem& GetRenderSystem();

    /**
     * @brief RenderSystemを読み取り専用で取得します。
     * @return RenderSystemへの読み取り専用参照を返します。
     */
    const RenderSystem& GetRenderSystem() const;

    /**
     * @brief WindowSystemを取得します。
     * @return WindowSystemへの参照を返します。
     */
    WindowSystem& GetWindowSystem();

    /**
     * @brief WindowSystemを読み取り専用で取得します。
     * @return WindowSystemへの読み取り専用参照を返します。
     */
    const WindowSystem& GetWindowSystem() const;

    /** @brief HKGameのUIエディタが操作するHUDを取得します。 */
    HudSystem& GetHudSystem();

    /** @brief 効果音の窓口を取得します。 @return クライアントの効果音です。 */
    ClientAudio& GetClientAudio();

    /** @brief 接続で採用された数値アドレスとファミリの表示文字列を取得します。 */
    // Transportが通知した採用経路のIP・ポート・アドレス族を含む保存済み文字列を返します。
    const std::string& GetConfirmedEndpointLabel() const;
    // クライアントの接続管理を取得する関数
    // 接続管理が生成済みならそのポインターを返し、未生成ならnullptrを返します。
    const std::string& GetLastConnectionDiagnostic() const { return lastConnectionDiagnostic; }
    const ClientConnection* GetConnection() const;
    const std::string& GetScenarioName() const;
    const std::string& GetScenarioExpectedResult() const;

    /**
     * @brief ローカルで即時反映する自分のPlayerObjectを登録します。
     * @details 以前の予測対象を解除して新しいObjectIdを登録し、初期Transformとカメラ追従・視点表示を合わせます。
     * @param[in] _objectId 対象のGameObjectのIDです(ローカルGameWorld上のIDです)。
     * @note 接続中は送信入力を即時予測し、Snapshot受信時はサーバー状態へ滑らかに補正します。
     *       未接続時はローカルSimulationだけで移動します。
     */
    void RegisterLocalPlayerObject(ObjectId _objectId);

    /**
     * @brief 通信なしのHKGameプレイテスト用ローカルPlayerを生成します。
     * @param[in] _position Playerを配置するワールド座標です。
     * @param[in] _yawDegrees Playerの初期Yaw角度です。
     * @return Playerを生成できた場合はtrueを返します。生成済みの場合もtrueを返します。
     */
    bool StartOfflinePlaySession(const Vector3& _position, float _yawDegrees);

    /**
     * @brief 通信なしのHKGameプレイテスト用ローカルPlayerを破棄します。
     */
    void StopOfflinePlaySession();

    /**
     * @brief ローカルPlayerへカメラを追従させるか設定します。
     * @param[in] _isEnabled 追従する場合はtrue、自由カメラにする場合はfalseです。
     */
    void SetCameraFollowEnabled(bool _isEnabled);

    /**
     * @brief カメラ自由移動入力を有効にします。
     * @param[in] _isEnabled 有効にする場合はtrueです。俯瞰プレイではtrueを指定します。
     */
    void SetFreeCameraMode(bool _isEnabled);

    /**
     * @brief ギズモ操作中のエディタカメラのキーボード移動を抑制します。
     * @param[in] _isSuppressed 移動を抑制する場合はtrueです。
     */
    void SetEditorCameraKeyboardSuppressed(bool _isSuppressed);

    /**
     * @brief 現在のカメラ視点に合わせてローカルPlayerの表示を更新します。
     */
    void RefreshLocalPlayerViewMode();

    /**
     * @brief 次に送信するPlayerCommandへ射撃入力を設定します。
     * @details Gameplay入力モードの場合だけ射撃フラグを立て、固定Tickまで要求を保持します。
     * @note 描画フレームと固定Tickの間で短い入力を取りこぼさないよう、送信まで要求を保持します。
     */
    void RequestAttack();

    /**
     * @brief 次に送信するPlayerCommandへ手動リロード入力を設定します。
     * @details Gameplay入力モードの場合だけリロードフラグを立て、固定Tickまで要求を保持します。
     * @note 描画フレームと固定Tickの間で短い入力を取りこぼさないよう、送信まで要求を保持します。
     */
    void RequestReload();

    /**
     * @brief 最後に受信した試合残り時間を取得します。
     * @details 最後にSnapshotから反映した残りミリ秒を返し、HUDのタイマー基準に使います。
     * @return 残り時間をミリ秒で返します。
     */
    std::uint32_t GetMatchRemainingMilliseconds() const;

    /**
     * @brief 最後に受信した試合開始状態を取得します。
     * @details Snapshotの適用時に保存した試合開始フラグを返します。
     * @return 試合開始済みの場合はtrueを返します。
     */
    bool IsMatchStarted() const;

    /**
     * @brief 最後に受信した試合終了状態を取得します。
     * @details Snapshotの適用時に保存した試合終了フラグを返します。
     * @return 試合終了済みの場合はtrueを返します。
     */
    bool IsMatchEnded() const;

    /**
     * @brief 最後に受信した試合一時停止状態を取得します。
     * @details Snapshotの適用時に保存した一時停止フラグを返します。
     * @return 試合進行が一時停止中の場合はtrueを返します。
     */
    bool IsMatchPaused() const;
    // 描画中の屈伸の割合を返します。初表示前は確定した姿勢を使います。
    float GetVisualCrouchWeight(const GameObject& object) const;

    /**
     * @brief 最後に受信したローカルPlayerのサーバー確定状態を取得します。
     * @details 保持しているローカルプレイヤーSnapshotへのポインタを返し、未取得ならnullptrを返します。
     * @return 未受信の場合はnullptr、受信済みの場合はSnapshotへのポインタです。
     */
    const PlayerStateSnapshot* GetLocalPlayerSnapshot() const;

    /** @brief 自分の入力確認が遅延中か、予測を停止しているかをHUDへ返します。 */
    INPUT_CONFIRMATION_STATE GetInputConfirmationState() const
    {
        return m_localPlayerPrediction.GetConfirmationState();
    }

    /**
     * @brief スコアボード表示キーが押されているか確認します。
     * @return Tabキーを長押し中の場合はtrueを返します。
     */
    bool IsScoreboardHeld() const;

    /** @brief 試合用HUDより優先する設定画面を開いているかを返します。 */
    bool IsSettingsOpen() const { return m_isSettingsOpen; }

    /** @brief Mキーで全体マップを開いているかを返します。 */
    bool IsBattleRoyaleMapOpen() const { return m_isBattleRoyaleMapOpen; }

    /**
     * @brief 接続で使用するプロファイルを設定します。
     * @details プロフィール保存先を保持して利用可能か確認し、正常なら保存済みの名前、異常ならエラー状態を設定します。
     * @param[in] _profile 接続中も排他ロックを保持する共有プロファイルです。nullptrでは一時ゲストIDを使用します。
     * @note EngineRuntime::Runを呼び出す前に設定します。
     */
    void ConfigureProfile(std::shared_ptr<ClientProfileStore> _profile);

    /** @brief 起動時のウィンドウ設定を保存します。 @param[in] _desc サイズと自動配置の設定です。 @note Runの前に呼び出します。 */
    void ConfigureWindow(const WindowCreateDesc& _desc);

    /**
     * @brief 現在のクライアント入力モードを取得します。
     * @details メニューと受信した生存状態から決まるGameplay・Dead・Menuの現在値を返します。
     * @return Gameplay、Dead、Menuのいずれかです。
     */
    CLIENT_INPUT_MODE GetInputMode() const;

    /** @brief HKClient用のタイトル・ロビー画面を有効化します。 @param[in] _transportFactory 選択した設定からTransportを生成する関数です。 @param[in] _profiles 接続先の一覧と初期選択です。 */
    // 参加時に使う生成関数と接続先表示を保存し、画面・デバッグ表示・入力モードの初期状態を決めます。
    void ConfigureFrontend(
        std::function<std::unique_ptr<INetworkTransport>(const ClientSettings&)> _transportFactory,
        ClientConnectionProfiles _profiles);
    /** @brief 未接続のロビーで接続方法を変更できるか確認します。 */
    bool CanChangeConnectionProfile() const;
    /** @brief 選択を保存できた場合だけ、表示と次回の接続先を一緒に切り替えます。 */
    bool SelectConnectionProfile(ClientConnectionProfileId _profileId);
    /** @brief タイトルと未接続ロビーではTransportをまだ作っていない場合があります。 */
    bool HasTransport() const { return m_transport != nullptr; }
    /** @brief ロビーと対戦用Transport生成処理を設定します。 @param[in] url 認証対象URLです。 @param[in] transportFactory 対戦接続の生成処理です。 @param[in] _lanHost ロビーへのLAN経路です。 */
    void ConfigureLobby(std::string url,
        std::function<std::unique_ptr<INetworkTransport>(const std::string&, std::uint16_t)> transportFactory,
        std::string _lanHost = {});
    /** @brief 現在のHKClient画面を取得します。 @return タイトル、ロビー、ゲームのいずれかです。 */
    // タイトル・ロビー・ゲームのうち、現在選ばれている画面状態を返します。
    CLIENT_FRONTEND_SCENE GetScene() const;
    /** @brief 現在の試合画面内の進行状態を取得します。 @return 待機、試合中、結果のいずれかです。 */
    // 終了済みなら結果、開始済みなら試合中、それ以外なら待機を返します。
    CLIENT_GAME_PHASE GetGamePhase() const;
    /** @brief 次フレームの先頭でロビーを開くよう要求します。 */
    // フロントエンド有効時にロビーを開く操作を保存し、後続の画面遷移処理へ渡します。
    void OpenLobby();
    /** @brief 次フレームの先頭で新しいTransportを使って接続を開始するよう要求します。 */
    // フロントエンドが有効でプロフィールが正常な場合だけ、参加操作を保留します。
    void JoinServer();
    bool CanChangeMap() const;
    bool RequestMapChange(const std::string& _path);
    void CancelMapChange();
    bool IsMapLoading() const { return m_pendingMap.has_value(); }
    const std::string& GetMapPath() const { return m_mapFilePath; }
    const std::string& GetMapName() const { return m_mapName; }
    const std::string& GetMapStatus() const { return m_mapStatus; }
    std::uint64_t GetMapFingerprint() const { return m_mapFingerprint; }

    /** @brief ロビーで送信するユーザー名を設定します。 @param[in] _userName 前後空白を除いた送信候補です。 @return 未接続かつ有効な名前を設定できた場合はtrueです。 */
    // 接続中の変更を拒否し、正規化と検証を通った名前を次回参加時の要求名として保持します。
    bool SetUserName(const std::string& _userName);
    /** @brief ロビーで送信するユーザー名を取得します。 @return 接続要求に使うユーザー名です。 */
    // プロフィールまたは名前変更で設定した、現在の要求名を参照で返します。
    const std::string& GetPlayerName() const;
    /** @brief 次フレームの先頭で切断してロビーへ戻るよう要求します。 */
    // フロントエンド有効時に退出先をロビーとして保存し、後続処理で切断と画面遷移を行います。
    void ReturnToLobby();
    /** @brief 次フレームの先頭で切断してタイトルへ戻るよう要求します。 */
    // フロントエンド有効時に退出先をタイトルとして保存し、後続処理で切断と画面遷移を行います。
    void ReturnToTitle();

    /**
     * @brief 将来のメニューUI用にMenu入力を開始または終了します。
     * @details メニュー入力フラグを保存して入力モードを再計算し、モード変更時に保持中の操作要求を消します。
     * @param[in] _isMenuInputActive Menuへ入る場合はtrue、Player状態に応じた入力へ戻す場合はfalseです。
     */
    void SetMenuInputActive(bool _isMenuInputActive);

    /**
     * @brief 通信Transportを取得します。
     * @details 所有しているTransportを参照で返します。Transportが存在する状態での呼び出しが前提です。
     * @return INetworkTransportへの参照を返します。
     * @note DebugGuiSystemがLossyTransportのデバッグ操作へdynamic_castするために使います。
     */
    INetworkTransport& GetTransport();

    /**
     * @brief ClientRuntimeのImGuiフレーム内で描画する追加UIを登録します。
     * @param[in] _debugGuiExtension ImGui描画処理です。空の関数で解除できます。
     * @note HKGameのマップエディタなど、実行ファイル固有のUIをエンジンのImGuiフレームへ追加します。
     */
    void SetDebugGuiExtension(std::function<void()> _debugGuiExtension);

    /**
     * @brief 標準のクライアント情報と通信品質ウィンドウの表示を切り替えます。
     * @param[in] _isVisible 表示する場合はtrue、実行ファイル固有UIだけを表示する場合はfalseです。
     */
    void SetBuiltInDebugGuiVisible(bool _isVisible);

    /** @brief 標準の3D地面グリッド表示を切り替えます。 @param[in] _isVisible 表示する場合はtrueです。 */
    void SetWorldGridVisible(bool _isVisible);

    /**
     * @brief 標準のクライアントデバッグウィンドウを表示するか確認します。
     * @return 表示する場合はtrueです。
     */
    bool IsBuiltInDebugGuiVisible() const;

    /** @brief 動作確認用の自動入力を取得します。 @return 自動入力への参照を返します。 */
    // 周期的な左右移動を生成するClientAutoInputを変更可能な参照で返します。
    ClientAutoInput& GetAutoInput();

    /** @brief このクライアントの操作をBOTに任せているか返します。 */
    bool IsBotControlled() const { return m_bot.has_value(); }
    /** @brief 接続と操作対象を変えずに入力元だけを切り替えます。 */
    void SetBotControlled(bool enabled);

    /** @brief 現在のマウス感度倍率を取得します。 @return 視点操作の感度倍率です。 */
    float GetMouseSensitivity() const;

    /**
     * @brief マウス感度倍率を変更します。
     * @param[in] _sensitivity 新しい感度倍率です。上下限へ丸めます。
     * @note ファイルへは保存しません。確定時にSaveClientOptionsを呼びます。
     */
    void SetMouseSensitivity(float _sensitivity);

    /** @brief 個人設定をファイルへ保存します。 */
    void SaveClientOptions();

    /**
     * @brief 登録済みの追加ImGui描画処理を実行します。
     */
    void RenderDebugGuiExtension();

protected:
    /**
     * @brief クライアントRuntimeを初期化します。
     * @details 識別情報・描画資源・同期対象の初期化処理を準備して接続を作り、フロントエンド省略時はHandshakeを開始します。
     * @return 初期化に成功した場合はtrueを返します。
     */
    bool OnInitialize() override;

    /**
     * @brief クライアントRuntimeを1フレーム進行します。
     * @details 画面遷移とTransportの時間更新後、入力・受信・接続監視・ワールド更新・描画を順に進めます。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     */
    void OnTick(float _deltaTime) override;

    /**
     * @brief クライアントRuntimeを終了処理します。
     * @details 接続済みなら切断通知のACKを期限まで待ち、同期状態・GameObject・描画や音の資源を順に解放します。
     */
    void OnShutdown() override;

private:
    struct PlayerAnimationState;


    /**
     * @brief 入力を取得します。
     */
    /**
     * @brief Menu入力中のカメラ注視点をキー操作で移動します。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     * @param[in] _isTextInputActive ImGuiがキーボード入力を占有している場合はtrueです。
     */
    void UpdateEditorCameraMove(float _deltaTime, bool _isTextInputActive);

    // 送信とローカル予測に使う操作を集める関数
    // 入力モードに応じて移動・照準・ジャンプ・射撃・リロードを読み、固定Tickで使う要求として保持します。
    void PollInput(float _deltaTime);
    // 対戦中のキー状態を現在の配置に従ってプレイヤー操作に変換します。
    void ReadPlayerActions(const KeyboardInput& keyboard, bool isFirstPerson, float _deltaTime);

    /**
     * @brief ネットワークパケットを受信して接続処理へ振り分けます。
     * @details 受信種別に応じて接続・Snapshot・戦闘イベント・設定を検証して反映し、Transportイベントも処理します。
     */
    void PollNetwork();
    void HandleServerPacket(ClientId source, PACKET_TYPE type, std::span<const std::uint8_t> payload);

    /**
     * @brief クライアント接続状態とHandshake再送時間を更新します。
     * @details 経過時間を接続管理へ渡してタイムアウトや切断を処理し、ウィンドウ未使用時はチャット入力も取り込みます。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     */
    void UpdateNetwork(float _deltaTime);

    /**
     * @brief Transportの異常イベントをRuntimeの切断処理へ反映します。
     * @details 確定した経路を表示用に保存し、サーバー向けReliable履歴が溢れた場合は切断して同期オブジェクトを消します。
     */
    void HandleTransportEvents();

    /**
     * @brief 終了通知の未ACKを受信または期限まで再送処理します。
     * @details 最大300msまで受信と再送更新を繰り返し、残ったACK待ち件数があれば警告を記録します。
     */
    void DrainReliable();

    /**
     * @brief 入力バッファのチャットをサーバーへ送信します。
     * @details 接続済みかつ空でない入力をClientId付きで直列化し、Reliableで送信します。
     * @return 送信処理を開始できた場合はtrueを返します。
     */
    bool SendChat();

    /**
     * @brief 拡張キー入力を次に送るPlayerCommandの移動入力へ反映します。
     * @details Gameplay入力モードの場合にキーコードを判定し、対応するX・Z方向の移動入力を設定します。
     * @param[in] _extendedKey _getchで取得した拡張キーコードです。
     * @note ウィンドウ入力と接続するまでの暫定的な移動入力です。
     */
    void ApplyArrowKeyInput(int _extendedKey);

    /**
     * @brief SnapshotのローカルPlayer生存状態から入力モードを更新します。
     * @details 死亡フラグを更新し、メニュー状態と合わせて実効入力モードを再計算します。
     * @param[in] _lifeState サーバーで確定した生存状態です。
     */
    void UpdateInputModeFromLifeState(PLAYER_LIFE_STATE _lifeState);

    /**
     * @brief 現在のPlayer状態とMenu開閉状態から実効入力モードを再計算します。
     * @details メニューを優先し、次に死亡状態でモードを決め、変更時は保持中の操作入力を破棄します。
     */
    void RefreshInputMode();

    /**
     * @brief モード切替時に保持中のPlayer操作入力を破棄します。
     * @details 移動量・ジャンプ・射撃・リロード・ADSを初期化し、モード切替後へ入力が持ち越されないようにします。
     */
    void ClearPlayerActionInput();
    bool ShouldCrouch(const GameObject* _localPlayer) const;
    /** @brief 本人の次の固定更新に使う移動、視点、操作要求を生成します。 */
    void UpdateBotInput();
    /** @brief 視認できる相手を選び直し、自分の視点から相手までの差分を返します。 */
    Vector3 UpdateBotTarget(ClientId selfId, const Vector3& eye, const Vector3& view);

    /**
     * @brief 現在の固定Tickに対応するPlayerCommandをサーバーへ送信します。
     * @details 現在入力へ通番・推定サーバーTick・表示遅延を付け、直近2入力までを同梱してUnreliableで送ります。
     * @return 送信したPlayerCommandを返します。送信できない場合はstd::nulloptです。
     */
    std::optional<PlayerCommand> SendPlayerCommand(bool _isCrouching);

    /**
     * @brief 受信したWorldSnapshotをクライアントのGameWorldへ反映します。
     * @details 本文を復元して古いTickを拒否し、SnapshotApplierで反映します。試合状態と受信統計を更新し、自分の未確認入力を再計算します。
     * @param[in] _payload WorldSnapshotのペイロードです。
     * @return 反映した場合はtrueを返します。
     */
    bool ApplySnapshot(const WorldSnapshot& _snapshot);

    /**
     * @brief クライアント側のGameWorldを更新します。
     * @details 固定更新と予測補正を進め、自分の描画補間・他者のSnapshot補間・演出・HUDを更新します。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     */
    void UpdateClient(float _deltaTime);

    /**
     * @brief オフラインプレイ中のPlayerStateをHUD用Snapshotへ反映します。
     */
    void UpdateOfflinePlayerSnapshot();

    /**
     * @brief クライアント側の固定Simulationを進行します。
     * @details 送信できた入力を予測履歴へ登録して共有Simulationへ適用し、消費済みの移動・単発要求を解除します。
     */
    void RunFixedSimulation();

    /**
     * @brief 送信した射撃入力の発砲演出を予測再生します。
     * @details 生存状態・弾薬・発砲間隔を確認し、発砲動作と音を再生します。射線はサーバー確定通知から描画します。
     * @param[in] _command サーバーへ送信済みのPlayerCommandです。
     */
    void PredictLocalFire(const PlayerCommand& _command);

    /**
     * @brief 試合切替や切断時に射線演出と発砲間隔を初期化します。
     */
    void ClearShotEffects();

    /**
     * @brief Snapshotから生成したGameObjectへ描画Componentを追加します。
     * @details プレイヤーには準備済みモデルを共有して設定し、読み込めなければ代替形状、それ以外には箱の描画を追加します。
     * @param[in,out] _object 初期化するGameObjectです。
     */
    void SetupSnapshotObject(GameObject& _object);

    /** @brief 接続前にプレイヤーの表示素材を準備し、再接続用にも保持します。 @return ウィンドウが閉じられていなければtrueです。 */
    // 未準備のモデルと付属素材を読み込み、処理の区切りでウィンドウと待機画面を更新して受信時の読み込みを減らします。
    bool PreparePlayerAssets();

    /** @brief プレイヤーモデルと既定武器を読み込みます。 @param[in,out] _renderer 読み込み先です。 @param[in] _progress 各読み込みの間に呼ぶ画面更新です。 @return モデルを使用できればtrueです。 */
    bool LoadPlayerPresentation(ModelRendererComponent& _renderer, const std::function<void()>& _progress = {});

    /**
     * @brief 保存済みのゲーム用モデルを解決し、利用できない場合はAkaiへ戻します。
     * @param[in] _modelHistoryPath 読み込むモデル履歴JSONです。省略時はゲームと共有するJSONを使用します。
     * @return 読み込み対象のモデルパスです。
     */
    static std::string ResolveGameModelPath(
        const std::filesystem::path& _modelHistoryPath = "Data/Models/AnimationEditorModels.json");

    /**
     * @brief サーバー確定の撃破通知を効果音とHUDへ反映します。
     * @details 撃破履歴をHUDへ追加し、自分が攻撃者の場合は撃破音と撃破マーカーも表示します。
     * @param[in] _message 受信した撃破情報です。
     */
    void HandlePlayerKilled(const PlayerKilledMessage& _message);

    /** @brief 聴取者と状態変化による効果音を更新します。 */
    // 前回と現在のプレイヤー・試合状態を比較して死亡・リロード・試合進行の音を選び、リスナー位置と音声再生を更新します。
    void UpdateAudio();

    /** @brief 補間後表示位置と同期済み状態からプレイヤーアニメーションを更新します。 @param[in] _deltaTime 経過秒数です。 */
    // 補間後の移動速度・向きと同期した生存・接地・照準状態から動作を選び、単発通知や足音も更新します。
    void UpdatePlayerAnimations(float _deltaTime);
    /** @brief 再生クリップに応じて付属モデルの表示とモデルを更新します。 @param[in,out] _renderer 対象のモデル描画Componentです。 @param[in,out] _state プレイヤーごとのアニメーション状態です。 @param[in] _clip 再生するクリップ名です。 */
    void ApplyClipAttachment(
        ModelRendererComponent& _renderer,
        PlayerAnimationState& _state,
        std::string_view _clip);

    /**
     * @brief 表示Tickに到達した受信アクションと自分の予測アクションを再生します。
     * @details 他者はSnapshot再生Tick、自分は推定サーバーTickで通知を取り出し、対象未生成や被弾中の発砲は再登録します。
     */
    void ProcessQueuedPlayerActions();

    /**
     * @brief 指定プレイヤーへ単発アニメーションを再生します。
     * @details モデルのHit・Fireクリップを開始して再生状態を保存します。被弾中の発砲は開始せずfalseを返します。
     * @param[in,out] _object 再生対象のプレイヤーGameObjectです。
     * @param[in] _actionType 再生する単発アクション種別です。
     * @return アニメーション再生を開始できた場合はtrueです。
     */
    bool PlayPlayerAction(
        GameObject& _object,
        PLAYER_ACTION_TYPE _actionType);

    /**
     * @brief ClientIdに対応するプレイヤーGameObjectを検索します。
     * @details ワールドの有効なPlayerStateを走査し、ClientIdが一致する最初のオブジェクトを返します。
     * @param[in] _clientId 検索するプレイヤーのClientIdです。
     * @return 対応するGameObject、見つからない場合はnullptrです。
     */
    GameObject* FindPlayerObject(ClientId _clientId);

    /**
     * @brief 現在のカメラ視点に合わせてローカルプレイヤーの表示状態を更新します。
     */
    void ApplyLocalPlayerViewMode();

    /** @brief 描画補間後の撃破者の目線へ、死亡中だけカメラを切り替えます。 */
    void UpdateSpectatorCamera();
    /** @brief 観戦対象のモデルと、死亡前に使っていたカメラ設定を復元します。 */
    void StopSpectating();

    /**
     * @brief 指定されたマップファイルからステージ表示用オブジェクトを生成します。
     */
    void LoadMapObjects();
    ObjectId CreateMapObject(const MapObjectData& _data, bool _strict, bool _hidden, GameWorld& world);
    /** @brief 同梱の対戦記録を読み込み、タイトル専用のカメラで繰り返し再生します。 */
    void UpdateTitleReplay(float deltaTime);
    /** @brief スタート後の名前入力とメニューを描画します。 */
    void RenderTitleMenu(const ImGuiViewport& viewport);
    /** @brief タイトルから開く試合履歴と再生操作を描画します。 */
    void RenderReplayPanel();
    /** @brief このロビーの参加履歴と取得状態を描きます。 */
    void RenderReplayLibrary();
    /** @brief 映像の再生と視点選択を操作します。 */
    void RenderReplayControls();
    /** @brief 戦闘通信から独立した取得、地形の準備、選手とカメラの更新を進めます。 */
    void UpdateReplay(float deltaTime);
    /** @brief 検証済み記録の再生準備を開始します。 */
    void OpenReplayWorld(std::unique_ptr<MatchReplay> replay);
    /** @brief 表示中の時刻に実際に残っていたリングと射線を描画します。 */
    void DrawReplayEffects();
    /** @brief 一時取得データと再生ワールドを破棄し、元の描画設定を復元します。 */
    void CloseReplay();
    void AdvanceMapChange();
    bool TryFollowServerMap();
    std::string lastConnectionDiagnostic;

    /**
     * @brief クライアント側の描画を行います。
     */
    void Render();

    /** @brief 対戦中のチーム表示とワールドを描画します。 */
    void DrawMatchWorld();

    /** @brief キュー済みのフロントエンド遷移を安全なフレーム先頭で実行します。 */
    // 参加時は名前とプロファイルを確認してTransportと接続を作り直し、Handshakeを開始します。退出時は接続を終了します。
    void ProcessFrontendAction();
    void UpdateLobby();
    /** @brief 通信断で同じ試合に戻れる場合だけ、次フレームに再接続を予約します。 */
    void HandleBattleDisconnect();
    /** @brief 元の参加券とマップを再設定し、通常のUDP接続処理へ渡します。 */
    void BeginMatchRejoin();
    /** @brief 応答待ちの失敗を再試行するか、診断を残してロビーへ戻るかを決めます。 */
    void HandleHandshakeFailure();
    void FailLobbyBattleJoin();
    void CancelLobbyMatch();
    /** @brief 現在のTransportへ接続を作り直し、UserIdと表示名を設定します。 @return 設定できた場合はtrueです。 */
    // TransportへClientConnectionを作り、プロファイルまたは一時UserIdとゲスト区分・表示名を設定します。
    bool CreateConnection();
    /** @brief 接続済みセッションを終了してTransportを破棄できる状態へ戻します。 */
    // 接続済みなら切断通知とACK待ちを行い、同期状態を消して次の接続に使う識別情報を設定し直します。
    void EndFrontendSession();
    /** @brief タイトル、ロビー、ゲーム用の全画面ImGuiを描画します。 */
    // 接続先・表示名・接続進行を表示し、名前の検証結果や接続状態に応じて参加・キャンセル・退出操作を受け付けます。
    void RenderFrontend();
    /** @brief 試合を背景に、復帰・設定・退出の操作を並べます。 */
    void RenderPauseMenu(const ImGuiViewport& _viewport);
    /** @brief 試合開始までの待機パネルを描画します。 */
    void RenderGameStatusPanel();
    /** @brief 音量・感度・キー配置の設定画面を描画します。 @param[in] _screenCenter 画面中心のスクリーン座標です。 */
    void RenderSettingsPanel(ImVec2 _screenCenter);
    // 操作名と現在のキーを表示し、変更する操作を選択します。
    void RenderKeyBindings();
    // 音量とマウス感度を調整します。
    void RenderAudioControls(float _width);
    /** @brief 設定画面を開きます。 */
    void OpenSettings();
    /** @brief 設定画面を閉じて個人設定を保存します。 */
    void CloseSettings();
    /** @brief 個人設定を範囲へ丸めて音量へ反映します。 */
    void ApplyClientOptions();
    // 切断した接続のゲーム状態を消す関数
    // 予測・入力・演出・試合情報を初期化し、Snapshotで追跡するオブジェクトを破棄してID対応を解除します。
    void ClearDisconnectedWorld();
    /** @brief 現在のマップから、名前表示用の外接箱と通常描画用の不透明な壁を別々に構築します。 */
    void RebuildMapOcclusion();
    bool HasRetainedMatchResults() const;

private:
    /** @brief 1プレイヤー分のクライアント導出アニメーション状態です。 */
    struct PlayerAnimationState
    {
        Vector3 m_previousRenderPosition{};
        bool m_hasPreviousPosition = false;
        float m_smoothedForwardSpeed = 0.0f;
        float m_smoothedStrafeSpeed = 0.0f;
        RemotePlayerMotionEstimate m_remoteMotionEstimate; //!< 他プレイヤーの描画専用の推定値です。
        PlayerJumpAnimationState m_jumpAnimation; //!< 踏み切り・滞空・着地を表示ごとに追跡します。
        PlayerCrouchAnimation m_crouch; //!< 視点、名前、代替モデルで共有する屈伸の進行度です。
        float m_firePoseSeconds = 0.0f; //!< 発砲後も移動クリップで構えを維持する残り時間です。
        bool m_isActionPlaying = false;
        bool m_isHitActionPlaying = false;
        std::string m_defaultWeaponModelPath; //!< クリップ別設定が空のときに戻す既定武器モデルです。
        AttachmentOffset m_defaultWeaponPose; //!< 初回適用前の既定武器姿勢です。
        bool m_hasDefaultWeaponPose = false; //!< 既定姿勢を取得済みの場合はtrueです。
        std::string m_appliedWeaponPoseClip; //!< 最後に姿勢を適用したクリップです。
        FootstepState m_footstep; //!< 足音の歩幅状態です。
    };

    std::unique_ptr<INetworkTransport> m_transport;
    std::optional<ClientConnection> m_connection;
    std::shared_ptr<ClientProfileStore> m_profile;
    std::shared_ptr<ClientProfileStore> m_historyProfile;
    ReplayHistory m_replayHistory;
    std::string m_replayLobbyUrl, m_replayLanHost, m_replayStatus;
    std::unique_ptr<LobbyClient> m_replayDownload;
    std::string m_replayMatch, m_replayRequest;
    std::unique_ptr<MatchReplay> m_replay;
    std::unique_ptr<GameWorld> m_replayWorld;
    std::unordered_map<std::uint32_t, ObjectId> m_replayActors;
    std::unordered_map<ObjectId, PlayerAnimationState> m_replayAnimationStates;
    std::optional<SceneCamera> m_beforeReplayCamera;
    SceneLighting m_beforeReplayLighting{};
    std::size_t m_replayMapIndex = 0;
    std::uint32_t m_replayPlayer = 0, m_replayOwner = 0;
    float m_replayTime = 0, m_replaySpeed = 1, m_replayHeight = 60;
    Vector3 m_replayCenter{};
    bool m_isReplayOpen = false, m_isReplayPlaying = false, m_isReplayPreparing = false;
    bool m_isTitleMenuOpen = false;
    bool m_isTitleReplayUnavailable = false;
    std::size_t m_titleCutIndex = 0;
    float m_titleCutTime = 0.0f;
    UserId m_ephemeralUserId{};
    std::function<std::unique_ptr<INetworkTransport>(const ClientSettings&)> m_frontendTransportFactory;
    ClientConnectionProfiles m_connectionProfiles;
    std::unique_ptr<LobbyClient> m_lobby;
    LobbyView lobbyView;
    bool isLobbyTransferPending = false;
    std::function<std::unique_ptr<INetworkTransport>(const std::string&, std::uint16_t)> m_lobbyTransportFactory;
    LobbyClient::State m_lobbyState;
    LobbyClient::State m_lobbyAssignment;
    MatchRejoinStore m_matchRejoin;
    bool m_isRejoining = false; //!< 復帰用マップの準備開始からUDP応答まで有効です。
    std::chrono::steady_clock::time_point m_rejoinDeadline{}, m_nextRejoinAttempt{};
    std::uint64_t m_lobbyRevision = 0;
    bool m_lobbyConnectRequested = false;
    bool m_lobbyJoinPending = false;
    std::uint64_t m_lobbyCommandPending = 0;
    std::string m_lobbyResult;
    std::string m_confirmedEndpointLabel; //!< 現在の接続で採用された経路です。
    std::string m_frontendEndpointLabel;
    std::string m_frontendStatus;
    std::string m_userName = "Player";
    enum class FRONTEND_ACTION : std::uint8_t
    {
        NONE,
        OPEN_LOBBY,
        MATCHMAKE,
        REJOIN,
        JOIN,
        RETURN_TO_LOBBY,
        RETURN_TO_TITLE,
    };
    FRONTEND_ACTION m_pendingFrontendAction = FRONTEND_ACTION::NONE;
    CLIENT_FRONTEND_SCENE m_frontendScene = CLIENT_FRONTEND_SCENE::GAME;
    float m_frontendHandshakeSeconds = 0.0f;
    bool m_isFrontendEnabled = false;
    bool m_isFrontendPauseMenu = false;
    bool m_isPreparingPlayerAssets = false; //!< 接続前の素材準備を表示中ならtrueです。
    std::shared_ptr<ModelRendererComponent> m_preparedPlayerRenderer; //!< 接続前に読み込んだ表示素材をロビー復帰後も保持します。
    bool m_isSettingsOpen = false; //!< 設定画面を表示中ならtrueです。
    ClientOptions m_options; //!< 音量・感度・キー配置の個人設定です。
    ClientOptions m_optionsBeforeEdit; //!< 編集せず閉じた別画面が保存済みの変更を上書きしないための比較用です。
    bool m_isKeyTab = false;
    ClientKeys::Action m_keyCapture = ClientKeys::Count; //!< Countなら入力待ちではありません。
    std::string m_bindingNotice;

    // 自動操作中だけ保持する追跡と巡回の状態です。
    struct BotState
    {
        ObjectId target = INVALID_OBJECT_ID;
        std::uint32_t tick = 0;
        std::uint32_t acquiredAt = 0;
        float heading = 0.0f;
        Vector3 lastPosition{};
    };
    std::optional<BotState> m_bot; //!< 手動時は空。端末ごとに独立し、設定ファイルには保存しません。
    ClientAutoInput m_autoInput; //!< デバッグパネルから切り替える自動入力です。
    bool m_hasProfileFailure = false;
    std::string m_inputBuffer;
    std::uint32_t m_commandSequence = 0;
    std::deque<PlayerCommand> m_recentCommands; //!< パケットロス対策で重複送信する直近入力です。
    float m_moveX = 0.0f;
    float m_moveZ = 0.0f;
    int m_previousCursorX = 0;
    int m_previousCursorY = 0;
    bool m_isPreviousCursorPositionAvailable = false;
    bool m_isFirstPersonCursorCaptured = false;
    bool m_isJumpRequested = false;
    bool m_isAttackRequested = false;
    bool m_isReloadRequested = false;
    bool m_isCrouchHeld = false; //!< しゃがみキーの保持状態です。
    bool m_isSprintHeld = false; //!< ダッシュキーの保持状態です。
    bool m_isAimHeld = false; //!< ADS入力を保持している場合はtrueです。
    bool m_isScoreboardHeld = false;
    bool m_isBattleRoyaleMapOpen = false;
    bool m_isHeadless = false;
    bool m_isLocalPlayerDead = false;
    ClientId m_spectatedClientId = INVALID_CLIENT_ID;
    ObjectId m_spectatedObjectId = INVALID_OBJECT_ID;
    CAMERA_VIEW_MODE m_beforeSpectateView = CAMERA_VIEW_MODE::FIRST_PERSON;
    float m_beforeSpectateYaw = 0.0f;
    float m_beforeSpectatePitch = 0.0f;
    bool m_isMenuInputActive = false;
    bool m_isBuiltInDebugGuiVisible = true; //!< 標準のクライアント情報と通信品質を表示する場合はtrueです。
    bool m_isWorldGridVisible = true; //!< 標準地面グリッドを表示する場合はtrueです。
    bool m_isOfflinePlaySession = false; //!< HKGameの通信なしプレイテスト中ならtrueです。
    bool m_isCameraFollowEnabled = true; //!< ローカルPlayerへカメラを追従させる場合はtrueです。
    bool m_isFreeCameraMode = false; //!< WASDをカメラへ割り当てる自由カメラ中ならtrueです。
    bool m_isEditorCameraKeyboardSuppressed = false; //!< ギズモのドラッグ中はカメラのキー移動を抑制します。
    CLIENT_INPUT_MODE m_inputMode = CLIENT_INPUT_MODE::GAMEPLAY;
    std::uint32_t nextPredictedFireTick = 0; //!< 発砲演出・弾切れ音の連続再生を抑える次回許可Tickです。
    std::uint32_t m_lastRuntimeSettingsRevision = 0; //!< 重複した設定再送で補間再生位置を戻さないための受信済み番号です。
    MatchStatus m_matchStatus;
    std::uint8_t m_selectedMatchMode = 0;
    std::uint32_t m_matchRemainingMilliseconds = 0; //!< 最後に受信した試合残り時間です。
    bool m_isMatchStarted = false; //!< 最後に受信した試合開始状態です。
    bool m_isMatchEnded = false; //!< 最後に受信した試合終了状態です。
    bool m_isMatchPaused = false; //!< 最後に受信した試合一時停止状態です。
    std::uint8_t m_matchInputEpoch = 0; //!< 最後に受信した入力世代です。
    std::optional<PlayerStateSnapshot> m_localPlayerSnapshot; //!< HUDが参照する最新のサーバー確定ローカルPlayer状態です。
    ObjectId m_localPlayerObjectId = INVALID_OBJECT_ID;
    ObjectId m_localPlayerServerObjectId = INVALID_OBJECT_ID;
    LocalPlayerPrediction m_localPlayerPrediction;
    Transform m_previousLocalPlayerTransform;
    float m_previousLocalCrouchStep = 0.0f; //!< 描画補間で使う前回の姿勢です。
    bool m_hasPreviousLocalPlayerTransform = false;
    GameWorld m_world;
    Simulation m_simulation;
    SnapshotApplier m_snapshotApplier;

    DeltaSnapshotStream::Receiver deltaReceiver;
    unsigned m_identityRequestCount = 0;
    std::chrono::steady_clock::time_point m_lastIdentityRequest{};
    std::chrono::steady_clock::time_point lastDefinitionRequest{};
    std::vector<PlayerScore> playerScores;
    SnapshotInterest snapshotInterest;
    bool isInterestRangeVisible = false;
    bool isCompactTelemetryVisible = false;
    bool isDebugGuiInputActive = false;
    AnimationSystem m_animationSystem;
    ClipAttachmentStore m_clipAttachmentStore{};
    std::unordered_map<ObjectId, PlayerAnimationState> m_playerAnimationStates;
    std::unordered_set<std::string> m_missingAnimationClipWarnings;
    PlayerActionQueue m_playerActionQueue;
    PlayerActionQueue m_localActionQueue;
    ShotTraceEffects m_shotTraceEffects;
    WindowCreateDesc m_windowDesc;
    WindowSystem m_windowSystem;
    RenderSystem m_renderSystem;
    HudSystem m_hudSystem;
    NametagOcclusion m_nametagOcclusion;
    WallOcclusion m_wallOcclusion;
    UiTextureCache m_frontendTextures; //!< Field Signalのメニュー画像を描画デバイスより先に破棄します。
    ClientAudio m_clientAudio;
    LocalPlayerAudioSample m_previousLocalPlayerAudio; //!< 前フレームのローカルPlayer音状態です。
    MatchAudioSample m_previousMatchAudio; //!< 前フレームの試合音状態です。
    DebugGuiSystem m_debugGuiSystem;
    ClientDebugGui m_clientDebugGui; //!< クライアント固有の診断パネルです。
    std::string m_scenarioName;
    std::string m_scenarioExpectedResult;
    std::uint64_t m_mapFingerprint = 0;
    std::string m_mapFilePath;
    std::string m_mapName, m_mapStatus, m_pendingMapPath;
    std::optional<MapData> m_pendingMap;
    std::vector<ObjectId> m_mapObjectIds, m_stagedMapObjectIds;
    std::size_t m_mapLoadIndex = 0;
    unsigned m_autoMapRetries = 0;
    std::string m_lobbyMapLoadAttempt; // 同じ割当てのアセット読込失敗を無限再試行しない。
    bool m_rejoinAfterMapChange = false;
    std::function<void()> m_debugGuiExtension;
};
