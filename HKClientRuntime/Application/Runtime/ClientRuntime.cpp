#include "ClientRuntime.h"
#include "HKClientRuntime/Application/Settings/ClientOptionsSerializer.h"
#include "HKClientRuntime/Presentation/UI/Frontend/FrontendWidgets.h"
#include <chrono>
#include <thread>
#include <utility>
#include <imgui.h>
#include "02-Debug/Logger.h"
#include "HKGameShared/World/GameCollisionLayers.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKClientRuntime/Presentation/Player/Rendering/PlayerRendererComponent.h"

// 初期化・更新順序・終了処理と公開状態の取得。

// 通信Transportを所有するクライアントRuntimeを作る関数
// Transportの所有権とヘッドレス指定・確認用シナリオ・マップパスを保存し、後続の初期化に備えます。
ClientRuntime::ClientRuntime(
    std::unique_ptr<INetworkTransport> _transport,
    bool _isHeadless,
    std::string _scenarioName,
    std::string _scenarioExpectedResult,
    std::string _mapFilePath)
    : m_transport(std::move(_transport))
    , m_isHeadless(_isHeadless)
    , m_scenarioName(std::move(_scenarioName))
    , m_scenarioExpectedResult(std::move(_scenarioExpectedResult))
    , m_mapFilePath(std::move(_mapFilePath))
{
    // 他プレイヤーの補間遅延は通信状態に合わせて自動調整します。デバッグUIで固定遅延へ戻せます。
    m_snapshotApplier.SetAdaptiveDelayEnabled(true);
}

/** @brief 起動時に使用するウィンドウ生成設定を保存します。 @param[in] _desc サイズと自動配置の設定です。 */
void ClientRuntime::ConfigureWindow(const WindowCreateDesc& _desc)
{
    m_windowDesc = _desc;
}

/**
 * @brief クライアントRuntimeと接続待機状態を初期化する関数です。
 * @details 識別情報・描画資源・同期対象の初期化処理を準備して接続を作り、フロントエンド省略時はHandshakeを開始します。
 * @return 初期化に成功した場合はtrueを返します。
 */
bool ClientRuntime::OnInitialize()
{
    if (!m_transport && !m_isFrontendEnabled)
    {
        Logger::Error("[ClientRuntime] Transport is null.");
        return false;
    }

    if (m_hasProfileFailure && !m_isFrontendEnabled)
    {
        Logger::Error("[ClientRuntime] " + m_frontendStatus);
        return false;
    }

    // 保存プロフィールを使わない場合も、Handshakeで接続試行を識別できるよう一時的な利用者IDを作ります。
    if (!m_profile && !UserIdUtility::IsValid(m_ephemeralUserId))
    {
        m_ephemeralUserId = UserIdUtility::Create();
        if (!UserIdUtility::IsValid(m_ephemeralUserId))
        {
            Logger::Error("[ClientRuntime] Could not create an ephemeral user ID.");
            return false;
        }
    }

    if (!m_isHeadless)
    {
        if (!m_windowSystem.Initialize(m_windowDesc))
        {
            Logger::Error("[ClientRuntime] Failed to initialize the window.");
            return false;
        }

        m_windowSystem.SetMessageHandler(DebugGuiSystem::ProcessWindowMessage);

        // 描画デバイスはRenderSystemが所有し、DebugGuiSystemはそれを借りて描画します。
        if (!m_renderSystem.Initialize(
            m_windowSystem.GetNativeHandle(),
            m_windowSystem.GetClientWidth(),
            m_windowSystem.GetClientHeight()))
        {
            m_windowSystem.SetMessageHandler(nullptr);
            return false;
        }

        if (!m_debugGuiSystem.Initialize(m_windowSystem.GetNativeHandle()))
        {
            m_renderSystem.Shutdown();
            m_windowSystem.SetMessageHandler(nullptr);
            return false;
        }
        if (!m_hudSystem.Initialize())
        {
            m_debugGuiSystem.Shutdown();
            m_renderSystem.Shutdown();
            m_windowSystem.SetMessageHandler(nullptr);
            return false;
        }
        // 音はゲーム進行に必須ではないため、失敗しても無音で続行します。
        (void)m_clientAudio.Initialize();
        // 個人設定が無い初回起動では既定値を使います。
        (void)ClientOptionsSerializer::Load(std::string(ClientOptionsSerializer::DEFAULT_PATH), m_options);
        ApplyClientOptions();
    }

    // Snapshotで新しい対象が生成された際に描画を準備できるよう、初期化処理を登録してからマップを読み込みます。
    m_snapshotApplier.SetObjectCreatedCallback(
        [this](GameObject& _object)
        {
            SetupSnapshotObject(_object);
        });

    ConfigureGameCollisionRules(m_world.CollisionSystem());
    LoadMapObjects();

    // 起動時にロビーを指定した場合は、前の試合への自動復帰でその要求を上書きしません。
    if (m_isFrontendEnabled && m_pendingFrontendAction != FRONTEND_ACTION::OPEN_LOBBY && m_matchRejoin.CanRejoin())
    {
        m_pendingFrontendAction = FRONTEND_ACTION::REJOIN;
    }

    if (m_hasProfileFailure || m_isFrontendEnabled)
    {
        return true;
    }

    // 利用者ID・名前を設定した接続管理を作ります。通常のフロントエンドでは参加操作までHandshake開始を待ちます。
    if (!CreateConnection())
    {
        Logger::Error("[ClientRuntime] Could not configure the connection identity.");
        return false;
    }
    if (!m_isFrontendEnabled)
    {
        // フロントエンドを省略する通信シナリオも、Handshakeより先に素材を用意します。
        bool areScenarioAssetsReady = true;
        if (!m_scenarioName.empty())
        {
            areScenarioAssetsReady = PreparePlayerAssets();
        }
        if (!areScenarioAssetsReady)
        {
            OnShutdown();
            return false;
        }
        m_connection->StartConnecting();
    }

    return true;
}

/**
 * @brief クライアントの更新、通信、画面遷移を1フレーム進行する関数です。
 * @details 画面遷移とTransportの時間更新後、入力・受信・接続監視・ワールド更新・描画を順に進めます。
 * @param[in] _deltaTime 前回フレームからの経過時間です。
 */
void ClientRuntime::OnTick(float _deltaTime)
{
    if (m_isReplayOpen)
    {
        if (m_windowSystem.IsInitialized() && !m_windowSystem.ProcessMessages()) RequestQuit();
        if (m_windowSystem.GetKeyboard().IsPressed(VK_ESCAPE)) CloseReplay();
        if (m_isReplayOpen) UpdateReplay(_deltaTime);
        else UpdateTitleReplay(0.0f);
        Render();
        return;
    }
    UpdateLobby();
    ProcessFrontendAction();
    AdvanceMapChange();
    const auto elapsedTime =
        std::chrono::duration_cast<NetworkProtocol::ConnectionDuration>(std::chrono::duration<float>{_deltaTime});
    if (m_transport)
    {
        m_transport->Update(elapsedTime);
    }

    // 操作入力を集めて受信を反映し、接続の成立・切断に応じて表示画面と操作可能なモードを更新します。
    PollInput(_deltaTime);
    CLIENT_CONNECTION_STATE stateBeforePoll = CLIENT_CONNECTION_STATE::DISCONNECTED;
    if (m_connection.has_value())
    {
        stateBeforePoll = m_connection->GetState();
    }
    PollNetwork();
    if (m_isFrontendEnabled)
    {
        if (m_connection.has_value())
        {
            if (stateBeforePoll == CLIENT_CONNECTION_STATE::CONNECTING)
            {
                if (m_connection->GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED)
                {
                    HandleHandshakeFailure();
                }
            }
        }
    }
    {
        bool isBattleConnectionEstablished = false;
        // 各条件を元の順序で確認し、成立した場合だけ後続の本処理へ進む。
        if (m_isFrontendEnabled)
        {
            if (m_connection.has_value())
            {
                if (m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED)
                {
                    isBattleConnectionEstablished = true;
                }
            }
        }
        if (isBattleConnectionEstablished)
        {
            // 復帰成功後も、次の切断に備えて直近のストリームIDを記録する。
            if (m_frontendScene != CLIENT_FRONTEND_SCENE::GAME && m_pendingFrontendAction == FRONTEND_ACTION::NONE &&
                m_historyProfile && m_lobby && m_lobby->IsTcp() &&
                !m_lobbyAssignment.matchId.empty() && !m_isMatchEnded &&
                !m_matchRejoin.Remember(m_lobbyAssignment, m_connection->GetClientId(), m_userName,
                                        m_mapFingerprint, m_connection->GetSnapshotStreamId()))
            {
                Logger::Warning("[MatchRejoin] Could not save ticket for restart.");
            }
            m_isRejoining = false;
            if (m_lobby)
            {
                if (m_lobby->IsTcp())
                {
                    if (!isLobbyTransferPending)
                    {
                        if (!m_lobbyAssignment.matchId.empty())
                        {
                            // 検証済みUDP HandshakeAckを受けた時点でだけ成功を報告する。
                            // ロビーTCPは成功報告の応答を待つ間も維持し、接続を先に閉じない。
                            isLobbyTransferPending = true;
                            m_replayHistory.Remember(m_replayLobbyUrl, m_lobbyAssignment, m_connection->GetClientId(), m_mapName);
                            m_lobbyCommandPending =
                                m_lobby->Submit(LobbyClient::Command::BattleSucceeded, m_lobbyAssignment.matchId);
                        }
                    }
                }
            }
            if (m_frontendScene != CLIENT_FRONTEND_SCENE::GAME)
            {
                // 設定中にマッチングが成立しても、入力待ちを対戦に持ち越しません。
                if (m_isSettingsOpen) CloseSettings();
                // ロビーで開いた診断画面がメニュー入力のまま残ると、試合開始時に操作できなくなります。
                SetBuiltInDebugGuiVisible(false);
            }
            m_frontendScene = CLIENT_FRONTEND_SCENE::GAME;
            m_frontendHandshakeSeconds = 0.0f;
            SetMenuInputActive(GetGamePhase() != CLIENT_GAME_PHASE::PLAYING || m_isMatchPaused ||
                               m_isFrontendPauseMenu);
        }
        else
        {
            if (m_isFrontendEnabled)
            {
                if (m_connection.has_value())
                {
                    if (m_frontendScene == CLIENT_FRONTEND_SCENE::GAME)
                    {
                        if (m_connection->GetState() == CLIENT_CONNECTION_STATE::DISCONNECTED)
                        {
                            if (!HasRetainedMatchResults())
                            {
                                HandleBattleDisconnect();
                            }
                        }
                    }
                }
            }
        }
    }
    UpdateNetwork(_deltaTime);
    UpdateClient(_deltaTime);
    if (m_isFrontendEnabled && m_frontendScene == CLIENT_FRONTEND_SCENE::TITLE && !m_isHeadless && !m_isSettingsOpen)
        UpdateTitleReplay(_deltaTime);
    Render();

    if (m_scenarioName == "client-graceful")
    {
        if (GetTimeSystem().GetTotalTime() >= 3.0f)
        {
            RequestQuit();
        }
    }
}

// クライアントの接続と実行資源を終了する関数
// 接続済みなら切断通知のACKを期限まで待ち、同期状態・GameObject・描画や音の資源を順に解放します。
void ClientRuntime::OnShutdown()
{
    CloseReplay();
    CancelMapChange();
    m_nametagOcclusion.Clear();
    m_wallOcclusion.Clear();
    // 接続済みなら切断理由を通知してACKを期限まで待ち、その後に接続と同期ワールドを片付けます。
    if (m_connection.has_value()
        && m_connection->GetState() == CLIENT_CONNECTION_STATE::CONNECTED)
    {
        m_connection->Disconnect(DISCONNECT_REASON::CLIENT_SHUTDOWN, true);
        DrainReliable();
    }
    ClearDisconnectedWorld();
    m_connection.reset();

    // ModelなどのGPUリソースを持つComponentを描画デバイスより先に破棄します。
    m_world.ForEachObject([](GameObject& _object)
    {
        _object.Destroy();
    });
    m_world.DestroyObjectProcess();
    m_preparedPlayerRenderer.reset();

    if (!m_isHeadless)
    {
        m_windowSystem.SetCursorVisible(true);
        m_windowSystem.SetMessageHandler(nullptr);
        m_hudSystem.Shutdown();
        // フロントエンドは画像と音の所有者を借りているため、先に参照を外します。
        FrontendWidgets::SetTextures(nullptr);
        FrontendWidgets::SetAudio(nullptr);
        m_frontendTextures.Clear();
        m_clientAudio.Shutdown();
        m_shotTraceEffects.Shutdown();
        m_debugGuiSystem.Shutdown();
        m_renderSystem.Shutdown();
        m_windowSystem.Shutdown();
    }
}

GameWorld& ClientRuntime::GetWorld()
{
    return m_world;
}

const GameWorld& ClientRuntime::GetWorld() const
{
    return m_world;
}

Simulation& ClientRuntime::GetSimulation()
{
    return m_simulation;
}

const Simulation& ClientRuntime::GetSimulation() const
{
    return m_simulation;
}

// Snapshot反映状態を参照する関数
// クライアントが保持するSnapshotApplierを読み取り専用参照で返します。
const SnapshotApplier& ClientRuntime::GetSnapshotApplier() const
{
    return m_snapshotApplier;
}

// 補間遅延の自動調整を切り替える関数
// SnapshotApplierへそのまま伝え、固定遅延へ戻すときの再生位置の設定し直しも任せます。
void ClientRuntime::SetAdaptiveInterpolationEnabled(bool _isEnabled)
{
    m_snapshotApplier.SetAdaptiveDelayEnabled(_isEnabled);
}

RenderSystem& ClientRuntime::GetRenderSystem()
{
    return m_renderSystem;
}

const RenderSystem& ClientRuntime::GetRenderSystem() const
{
    return m_renderSystem;
}

WindowSystem& ClientRuntime::GetWindowSystem()
{
    return m_windowSystem;
}

const WindowSystem& ClientRuntime::GetWindowSystem() const
{
    return m_windowSystem;
}

/** @brief HKGameのUIエディタが操作するHUDを取得します。 */
ClientAudio& ClientRuntime::GetClientAudio()
{
    return m_clientAudio;
}

HudSystem& ClientRuntime::GetHudSystem()
{
    return m_hudSystem;
}

// クライアントの接続管理を取得する関数
// 接続管理が生成済みならそのポインターを返し、未生成ならnullptrを返します。
const ClientConnection* ClientRuntime::GetConnection() const
{
    if (m_connection.has_value())
    {
        return &m_connection.value();
    }
    return nullptr;
}

const std::string& ClientRuntime::GetScenarioName() const { return m_scenarioName; }

const std::string& ClientRuntime::GetScenarioExpectedResult() const { return m_scenarioExpectedResult; }

/**
 * @brief 次に送信するPlayerCommandへ射撃入力を設定する関数です。
 * @details Gameplay入力モードの場合だけ射撃フラグを立て、固定Tickまで要求を保持します。
 */
void ClientRuntime::RequestAttack()
{
    if (m_inputMode != CLIENT_INPUT_MODE::GAMEPLAY)
    {
        return;
    }
    m_isAttackRequested = true;
}

// 次に送信するPlayerCommandへ手動リロード入力を設定する関数
// Gameplay入力モードの場合だけリロードフラグを立て、固定Tickまで要求を保持します。
void ClientRuntime::RequestReload()
{
    if (m_inputMode != CLIENT_INPUT_MODE::GAMEPLAY)
    {
        return;
    }
    m_isReloadRequested = true;
}

// 最後に受信した試合残り時間を取得する関数
// 最後にSnapshotから反映した残りミリ秒を返し、HUDのタイマー基準に使います。
std::uint32_t ClientRuntime::GetMatchRemainingMilliseconds() const
{
    return m_matchRemainingMilliseconds;
}

// 最後に受信した試合開始状態を取得する関数
// Snapshotの適用時に保存した試合開始フラグを返します。
bool ClientRuntime::IsMatchStarted() const
{
    return m_isMatchStarted;
}

// 最後に受信した試合終了状態を取得する関数
// Snapshotの適用時に保存した試合終了フラグを返します。
bool ClientRuntime::IsMatchEnded() const
{
    return m_isMatchEnded;
}

/**
 * @brief 最後に受信した試合一時停止状態を取得する関数です。
 * @details Snapshotの適用時に保存した一時停止フラグを返します。
 * @return 試合進行が一時停止中の場合はtrueを返します。
 */
bool ClientRuntime::IsMatchPaused() const
{
    return m_isMatchPaused;
}

/**
 * @brief 最後に受信したローカルPlayerのサーバー確定状態を取得します。
 * @details 保持しているローカルプレイヤーSnapshotへのポインタを返し、未取得ならnullptrを返します。
 * @return 未受信の場合はnullptr、受信済みの場合はSnapshotへのポインタです。
 */
const PlayerStateSnapshot* ClientRuntime::GetLocalPlayerSnapshot() const
{
    if (m_localPlayerSnapshot.has_value())
    {
        return &m_localPlayerSnapshot.value();
    }
    return nullptr;
}

/**
 * @brief スコアボード表示キーが押されているか確認します。
 * @return Tabキーを長押し中の場合はtrueを返します。
 */
bool ClientRuntime::IsScoreboardHeld() const
{
    return m_isScoreboardHeld;
}

/**
 * @brief 現在のクライアント入力モードを取得する関数です。
 * @details メニューと受信した生存状態から決まるGameplay・Dead・Menuの現在値を返します。
 * @return Gameplay、Dead、Menuのいずれかです。
 */
CLIENT_INPUT_MODE ClientRuntime::GetInputMode() const
{
    return m_inputMode;
}

/**
 * @brief 将来のメニューUI用にMenu入力を開始または終了する関数です。
 * @details メニュー入力フラグを保存して入力モードを再計算し、モード変更時に保持中の操作要求を消します。
 * @param[in] _isMenuInputActive Menuへ入る場合はtrue、Player状態に応じた入力へ戻す場合はfalseです。
 */
void ClientRuntime::SetMenuInputActive(bool _isMenuInputActive)
{
    m_isMenuInputActive = _isMenuInputActive;
    RefreshInputMode();
}

// 今回の接続で採用したアドレスとファミリを表示用に返します。
// Transportが通知した採用経路のIP・ポート・アドレス族を含む保存済み文字列を返します。
const std::string& ClientRuntime::GetConfirmedEndpointLabel() const
{
    return m_confirmedEndpointLabel;
}

// 現在の通信Transportを取得します。
// 所有しているTransportを参照で返します。Transportが存在する状態での呼び出しが前提です。
INetworkTransport& ClientRuntime::GetTransport()
{
    return *m_transport;
}

void ClientRuntime::SetDebugGuiExtension(std::function<void()> _debugGuiExtension)
{
    m_debugGuiExtension = std::move(_debugGuiExtension);
}

/** @brief 標準のクライアントデバッグウィンドウの表示を切り替えます。 */
void ClientRuntime::SetBuiltInDebugGuiVisible(bool _isVisible)
{
    m_isBuiltInDebugGuiVisible = _isVisible;
    if (!_isVisible)
    {
        isDebugGuiInputActive = false;
        RefreshInputMode();
    }
}

// 標準の3D地面グリッド表示を切り替える関数
void ClientRuntime::SetWorldGridVisible(bool _isVisible)
{
    m_isWorldGridVisible = _isVisible;
}

/** @brief 標準のクライアントデバッグウィンドウを表示するか確認します。 */
bool ClientRuntime::IsBuiltInDebugGuiVisible() const
{
    return m_isBuiltInDebugGuiVisible;
}

// 通信確認に使う自動入力設定を取得する関数
// 周期的な左右移動を生成するClientAutoInputを変更可能な参照で返します。
ClientAutoInput& ClientRuntime::GetAutoInput()
{
    return m_autoInput;
}

float ClientRuntime::GetMouseSensitivity() const
{
    return m_options.m_mouseSensitivity;
}

void ClientRuntime::SetMouseSensitivity(float _sensitivity)
{
    m_options.m_mouseSensitivity = _sensitivity;
    ApplyClientOptions();
}

void ClientRuntime::RenderDebugGuiExtension()
{
    if (m_debugGuiExtension)
    {
        m_debugGuiExtension();
    }
}

/** @brief ギズモ操作に合わせてカメラのキー移動を抑制します。 @param[in] _isSuppressed 抑制する場合はtrueです。 */
void ClientRuntime::SetEditorCameraKeyboardSuppressed(bool _isSuppressed)
{
    m_isEditorCameraKeyboardSuppressed = _isSuppressed;
}

// 切断した接続のゲーム状態を消す関数
// 予測・入力・演出・試合情報を初期化し、Snapshotで追跡するオブジェクトを破棄してID対応を解除します。
bool ClientRuntime::HasRetainedMatchResults() const
{
    if (!m_isFrontendEnabled)
    {
        // 画面を使わない経路には、ユーザーの結果確認操作がありません。
        return false;
    }

    if (m_frontendScene != CLIENT_FRONTEND_SCENE::GAME)
    {
        // ロビーやタイトルへ戻る操作では、古い試合を保持しません。
        return false;
    }

    return m_isMatchEnded;
}

bool ClientRuntime::IsInterestRangeVisible() const
{
    return isInterestRangeVisible;
}

void ClientRuntime::SetInterestRangeVisible(bool _isVisible)
{
    isInterestRangeVisible = _isVisible;
}

float ClientRuntime::GetInterestRadius() const
{
    return snapshotInterest.radius;
}

Vector3 ClientRuntime::GetInterestCenter() const
{
    return snapshotInterest.center;
}

float ClientRuntime::GetInterestHysteresis() const
{
    return snapshotInterest.hysteresis;
}

const std::vector<PlayerScore>& ClientRuntime::GetPlayerScores() const
{
    return playerScores;
}

// 現接続の可視定義と一致するサーバー確定名を描画側へ返す関数
std::string_view ClientRuntime::GetPlayerDisplayName(ClientId _clientId) const
{
    return deltaReceiver.GetPlayerDisplayName(_clientId);
}
