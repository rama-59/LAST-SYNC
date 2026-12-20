#include "ClientRuntime.h"
#include "02-Debug/Logger.h"
#include <algorithm>
#include <conio.h>
#include <imgui.h>
#include "05-Input/KeyboardInput.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/Input/PlayerCommand.h"

// 入力の収集と操作モード・エディタカメラの更新。

namespace
{
    constexpr float CAMERA_ROTATION_SENSITIVITY = 0.2f;
    constexpr float CAMERA_ZOOM_STEP = 1.0f;
    constexpr float CAMERA_PAN_SPEED = 12.0f; //!< エディタ視点移動の1秒あたりの移動距離です。

}

// Menu入力中のカメラ注視点をキー操作で移動する関数
void ClientRuntime::UpdateEditorCameraMove(float _deltaTime, bool _isTextInputActive)
{
    if (m_isEditorCameraKeyboardSuppressed || _isTextInputActive
        || !std::isfinite(_deltaTime) || _deltaTime <= 0.0f)
    {
        return;
    }

    const KeyboardInput& keyboard = m_windowSystem.GetKeyboard();
    float moveInputX = keyboard.GetAxis('A', 'D');
    if (!m_isFreeCameraMode)
    {
        moveInputX += keyboard.GetAxis(VK_LEFT, VK_RIGHT);
    }
    const float localMoveX = std::clamp(moveInputX, -1.0f, 1.0f);
    float moveInputZ = keyboard.GetAxis('S', 'W');
    if (!m_isFreeCameraMode)
    {
        moveInputZ += keyboard.GetAxis(VK_DOWN, VK_UP);
    }
    const float localMoveZ = std::clamp(moveInputZ, -1.0f, 1.0f);
    float localMoveY = 0.0f;
    if (keyboard.IsDown(VK_SPACE))
    {
        localMoveY += 1.0f;
    }
    if (keyboard.IsDown(VK_SHIFT))
    {
        localMoveY -= 1.0f;
    }
    if (localMoveX == 0.0f && localMoveY == 0.0f && localMoveZ == 0.0f)
    {
        return;
    }

    SceneCamera& camera = m_renderSystem.GetCamera();
    const DirectX::XMFLOAT3 forward = camera.GetHorizontalForward();
    const DirectX::XMFLOAT3 right = camera.GetHorizontalRight();
    float moveX = right.x * localMoveX + forward.x * localMoveZ;
    float moveZ = right.z * localMoveX + forward.z * localMoveZ;
    const float moveLength = std::sqrt(moveX * moveX + moveZ * moveZ);
    if (moveLength > 1.0f)
    {
        moveX /= moveLength;
        moveZ /= moveLength;
    }

    const float moveDistance = CAMERA_PAN_SPEED * _deltaTime;
    camera.MoveTarget(DirectX::XMFLOAT3{
        moveX * moveDistance,
        localMoveY * moveDistance,
        moveZ * moveDistance });
}

// 送信とローカル予測に使う操作を集める関数
// 入力モードに応じて移動・照準・ジャンプ・射撃・リロードを読み、固定Tickで使う要求として保持します。
void ClientRuntime::PollInput(float _deltaTime)
{
    bool areMessagesProcessed = true;
    if (m_windowSystem.IsInitialized())
    {
        areMessagesProcessed = m_windowSystem.ProcessMessages();
    }
    if (!areMessagesProcessed)
    {
        RequestQuit();
        return;
    }

    if (!m_windowSystem.IsInitialized())
    {
        return;
    }

    const KeyboardInput& keyboard = m_windowSystem.GetKeyboard();
    if (m_keyCapture != ClientKeys::Count)
    {
        // 変更中のキーをデバッグショートカットやメニューの終了操作へ流しません。
        if (keyboard.IsPressed(VK_ESCAPE))
        {
            m_keyCapture = ClientKeys::Count;
            m_bindingNotice.clear();
        }
        return;
    }
    const auto& keys = m_options.m_bindings;
    using K = ClientKeys;
    if (keyboard.IsPressed(VK_F1))
    {
        isCompactTelemetryVisible = !isCompactTelemetryVisible;
    }
    if (keyboard.IsPressed(VK_F2))
    {
        // 観測用のグラフは表示だけを切り替え、プレイヤーの入力モードを維持する。
        m_clientDebugGui.ToggleNetworkGraphs();
    }
    if (keyboard.IsPressed(VK_F3))
    {
        m_isBuiltInDebugGuiVisible = !m_isBuiltInDebugGuiVisible;
        // F3から開いたGUIではカーソルを解放し、クリックを射撃へ流しません。
        isDebugGuiInputActive = m_isBuiltInDebugGuiVisible;
        RefreshInputMode();
    }
    if (m_isFrontendEnabled
        && (m_frontendScene != CLIENT_FRONTEND_SCENE::GAME
            || GetGamePhase() != CLIENT_GAME_PHASE::PLAYING
            || m_isMatchPaused
            || m_isFrontendPauseMenu))
    {
        m_windowSystem.SetCursorVisible(true);
        m_isFirstPersonCursorCaptured = false;
        m_isPreviousCursorPositionAvailable = false;
        ClearPlayerActionInput();
        if (keyboard.IsPressed(VK_ESCAPE) && m_isSettingsOpen)
        {
            m_clientAudio.PlayUi(GAME_SOUND::UI_BACK);
            CloseSettings();
        }
        else if (keyboard.IsPressed(VK_ESCAPE))
        {
            m_clientAudio.PlayUi(GAME_SOUND::UI_BACK);
            if (m_frontendScene == CLIENT_FRONTEND_SCENE::TITLE)
            {
                // 名前入力から表紙へ戻す。タイトル上のEscではロビーへ参加しない。
                m_isTitleMenuOpen = false;
            }
            else if (m_frontendScene == CLIENT_FRONTEND_SCENE::LOBBY)
            {
                ReturnToTitle();
            }
            else if (m_isFrontendPauseMenu)
            {
                m_isFrontendPauseMenu = false;
                SetMenuInputActive(GetGamePhase() != CLIENT_GAME_PHASE::PLAYING || m_isMatchPaused);
            }
            else if (GetGamePhase() == CLIENT_GAME_PHASE::PLAYING)
            {
                // サーバー停止中も退出メニューを開けます。試合の停止状態自体は変更しません。
                m_isFrontendPauseMenu = true;
                SetMenuInputActive(true);
            }
            else
            {
                ReturnToLobby();
            }
        }
        return;
    }

    if (m_isFrontendEnabled && keyboard.IsPressed(VK_ESCAPE))
    {
        m_isFrontendPauseMenu = true;
        SetMenuInputActive(true);
        return;
    }
    // ADSは押しっぱなし状態のため、毎フレーム現在値で上書きします。
    m_isAimHeld = false;
    m_isCrouchHeld = false;
    m_isSprintHeld = false;
    m_isScoreboardHeld = keyboard.IsDown(keys[K::Scoreboard]);
    if (m_inputMode != CLIENT_INPUT_MODE::MENU
        && !m_isScoreboardHeld && keyboard.IsPressed(keys[K::Map]))
    {
        m_isBattleRoyaleMapOpen = !m_isBattleRoyaleMapOpen;
    }
    // 観戦中もTABと地図を操作できる。視線と移動は観戦対象の複製に従う。
    if (m_inputMode == CLIENT_INPUT_MODE::DEAD && IsValidClientId(m_spectatedClientId)) return;
    // カメラの固定キーと対戦操作が重なった場合は、プレイヤーの割り当てを優先する。
    const bool isMenuInput = m_inputMode == CLIENT_INPUT_MODE::MENU;
    const auto IsCameraKeyPressed = [&](int _key)
    {
        if (!keyboard.IsPressed(_key))
        {
            return false;
        }
        if (isMenuInput)
        {
            return true;
        }
        const auto& bindings = m_options.m_bindings.keys;
        return std::find(bindings.begin(), bindings.end(), _key) == bindings.end();
    };

    if (m_inputMode == CLIENT_INPUT_MODE::GAMEPLAY)
    {
        if (!m_isFreeCameraMode)
        {
            if (IsCameraKeyPressed('V'))
            {
                const auto viewMode = m_renderSystem.GetCamera().ToggleViewMode();
                ApplyLocalPlayerViewMode();
                if (viewMode == CAMERA_VIEW_MODE::FIRST_PERSON)
                {
                    Logger::Info("[Camera] View mode changed. Mode = FirstPerson");
                }
                else
                {
                    Logger::Info("[Camera] View mode changed. Mode = ThirdPerson");
                }
            }
        }
    }

    // BOT中はマウスを捕捉しません。F3、Esc、視点切り替えなどのUI操作は上で処理済みです。
    if (m_bot && !m_isFreeCameraMode)
    {
        m_windowSystem.SetCursorVisible(true);
        m_isFirstPersonCursorCaptured = false;
        m_isPreviousCursorPositionAvailable = false;
        return;
    }

    SceneCamera& camera = m_renderSystem.GetCamera();
    if (isMenuInput)
    {
        m_windowSystem.SetCursorVisible(true);
        m_isFirstPersonCursorCaptured = false;
    }

    const bool isFirstPerson = !isMenuInput && camera.GetViewMode() == CAMERA_VIEW_MODE::FIRST_PERSON;
    int cursorX = 0;
    int cursorY = 0;
    if (m_windowSystem.GetCursorPosition(cursorX, cursorY))
    {
        if (isFirstPerson)
        {
            const int centerX = m_windowSystem.GetClientWidth() / 2;
            const int centerY = m_windowSystem.GetClientHeight() / 2;
            if (m_isFirstPersonCursorCaptured)
            {
                const float yawDelta = static_cast<float>(cursorX - centerX)
                    * CAMERA_ROTATION_SENSITIVITY * m_options.m_mouseSensitivity;
                const float pitchDelta = static_cast<float>(centerY - cursorY)
                    * CAMERA_ROTATION_SENSITIVITY * m_options.m_mouseSensitivity;
                camera.Rotate(yawDelta, pitchDelta);
            }

            m_windowSystem.SetCursorVisible(false);
            m_isFirstPersonCursorCaptured =
                m_windowSystem.SetCursorPosition(centerX, centerY);
            m_isPreviousCursorPositionAvailable = false;
        }
        else
        {
            m_windowSystem.SetCursorVisible(true);
            m_isFirstPersonCursorCaptured = false;
            if (m_isPreviousCursorPositionAvailable && keyboard.IsDown(keys[K::Aim]))
            {
                const float yawDelta = static_cast<float>(cursorX - m_previousCursorX)
                    * CAMERA_ROTATION_SENSITIVITY * m_options.m_mouseSensitivity;
                const float pitchDelta = static_cast<float>(m_previousCursorY - cursorY)
                    * CAMERA_ROTATION_SENSITIVITY * m_options.m_mouseSensitivity;
                camera.Rotate(yawDelta, pitchDelta);
            }

            m_previousCursorX = cursorX;
            m_previousCursorY = cursorY;
            m_isPreviousCursorPositionAvailable = true;
        }
    }
    else
    {
        m_windowSystem.SetCursorVisible(true);
        m_isFirstPersonCursorCaptured = false;
        m_isPreviousCursorPositionAvailable = false;
    }

    // デバッグ用ズームは固定キー。対戦操作に割り当てたキーではカメラを動かさない。
    const bool isTextInputActive = m_debugGuiSystem.IsKeyboardCaptured();
    if (!isTextInputActive)
    {
        if (IsCameraKeyPressed('Q'))
        {
            camera.Zoom(CAMERA_ZOOM_STEP);
        }
        if (IsCameraKeyPressed('E'))
        {
            camera.Zoom(-CAMERA_ZOOM_STEP);
        }
        else if (IsCameraKeyPressed('F'))
        {
            camera.Zoom(-CAMERA_ZOOM_STEP);
        }
    }

    if (m_isFreeCameraMode)
    {
        UpdateEditorCameraMove(_deltaTime, isTextInputActive);
    }

    if (isMenuInput)
    {
        // Menu入力ではPlayerへ追従しないため、注視点そのものをキー操作で動かします。
        UpdateEditorCameraMove(_deltaTime, isTextInputActive);
        return;
    }

    if (m_inputMode != CLIENT_INPUT_MODE::GAMEPLAY)
    {
        return;
    }

    ReadPlayerActions(keyboard, isFirstPerson, _deltaTime);
}

// 入力元のキーボードと視点、経過時間から送信・予測に使う操作を更新します。
void ClientRuntime::ReadPlayerActions(const KeyboardInput& keyboard, bool isFirstPerson, float _deltaTime)
{
    using K = ClientKeys;
    const auto& keys = m_options.m_bindings;
    // 照準キーは三人称の旋回も兼ねるため、一人称のカーソル捕捉中だけADSに使います。
    m_isAimHeld = isFirstPerson
        && m_isFirstPersonCursorCaptured
        && keyboard.IsDown(keys[K::Aim]);

    // 自由カメラの下降操作をダッシュと兼用しません。
    m_isCrouchHeld = !m_isFreeCameraMode && keyboard.IsDown(keys[K::Crouch]);
    m_isSprintHeld = !m_isFreeCameraMode && !m_isCrouchHeld && keyboard.IsDown(keys[K::Sprint]);

    float moveInputX = 0.0f;
    if (m_isFreeCameraMode)
    {
        moveInputX = keyboard.GetAxis(VK_LEFT, VK_RIGHT);
    }
    else
    {
        moveInputX = keyboard.GetAxis(keys[K::Left], keys[K::Right]) +
                     keyboard.GetAxis(keys[K::LeftAlt], keys[K::RightAlt]);
    }
    float localMoveX = std::clamp(moveInputX, -1.0f, 1.0f);
    // 自動左右移動は、手動の左右入力が無いときだけ使います。
    const float autoMoveX = m_autoInput.UpdateStrafe(_deltaTime);
    if (localMoveX == 0.0f)
    {
        localMoveX = autoMoveX;
    }
    float moveInputZ = 0.0f;
    if (m_isFreeCameraMode)
    {
        moveInputZ = keyboard.GetAxis(VK_DOWN, VK_UP);
    }
    else
    {
        moveInputZ = keyboard.GetAxis(keys[K::Backward], keys[K::Forward]) +
                     keyboard.GetAxis(keys[K::BackwardAlt], keys[K::ForwardAlt]);
    }
    const float localMoveZ = std::clamp(moveInputZ, -1.0f, 1.0f);
    const DirectX::XMFLOAT3 cameraForward = m_renderSystem.GetCamera().GetHorizontalForward();
    const DirectX::XMFLOAT3 cameraRight = m_renderSystem.GetCamera().GetHorizontalRight();
    float cameraMoveX = cameraRight.x * localMoveX + cameraForward.x * localMoveZ;
    float cameraMoveZ = cameraRight.z * localMoveX + cameraForward.z * localMoveZ;
    const float moveLength = std::sqrt(cameraMoveX * cameraMoveX + cameraMoveZ * cameraMoveZ);

    if (moveLength > 1.0f)
    {
        cameraMoveX /= moveLength;
        cameraMoveZ /= moveLength;
    }

    // 描画フレーム中の短い入力も、次の固定Tickまで保持します。
    if (localMoveX != 0.0f || localMoveZ != 0.0f)
    {
        m_moveX = cameraMoveX;
        m_moveZ = cameraMoveZ;
    }

    if (keyboard.IsDown(keys[K::Jump]) || keyboard.IsPressed(keys[K::Jump]))
    {
        m_isJumpRequested = true;
    }

    if (keyboard.IsDown(keys[K::Fire]) || keyboard.IsPressed(keys[K::Fire]))
    {
        RequestAttack();
    }

    if (keyboard.IsPressed(keys[K::Reload]))
    {
        RequestReload();
    }

}

/**
 * @brief 拡張キー入力を次に送るPlayerCommandの移動入力へ反映します。
 * @details Gameplay入力モードの場合にキーコードを判定し、対応するX・Z方向の移動入力を設定します。
 * @param[in] _extendedKey _getchで取得した拡張キーコードです。
 * @note ウィンドウ入力と接続するまでの暫定的な移動入力です。
 */
void ClientRuntime::ApplyArrowKeyInput(int _extendedKey)
{
    if (m_inputMode != CLIENT_INPUT_MODE::GAMEPLAY)
    {
        return;
    }

    constexpr int ARROW_KEY_UP = 72;
    constexpr int ARROW_KEY_LEFT = 75;
    constexpr int ARROW_KEY_RIGHT = 77;
    constexpr int ARROW_KEY_DOWN = 80;

    switch (_extendedKey)
    {
    case ARROW_KEY_UP:
        m_moveZ = 1.0f;
        return;
    case ARROW_KEY_DOWN:
        m_moveZ = -1.0f;
        return;
    case ARROW_KEY_LEFT:
        m_moveX = -1.0f;
        return;
    case ARROW_KEY_RIGHT:
        m_moveX = 1.0f;
        return;
    default:
        return;
    }
}

/**
 * @brief SnapshotのローカルPlayer生存状態から入力モードを更新する関数です。
 * @details 死亡フラグを更新し、メニュー状態と合わせて実効入力モードを再計算します。
 * @param[in] _lifeState サーバーで確定した生存状態です。
 */
void ClientRuntime::UpdateInputModeFromLifeState(PLAYER_LIFE_STATE _lifeState)
{
    if (!m_isLocalPlayerDead && _lifeState == PLAYER_LIFE_STATE::DEAD)
    {
        // メニュー中の死亡でも復活後へ移動履歴や単発操作を持ち越しません。
        m_localPlayerPrediction.Reset();
        m_recentCommands.clear();
    }
    m_isLocalPlayerDead = _lifeState == PLAYER_LIFE_STATE::DEAD;
    if (m_bot && m_isLocalPlayerDead) *m_bot = {};
    if (!m_isLocalPlayerDead) StopSpectating();
    RefreshInputMode();
}

/**
 * @brief 現在のPlayer状態とMenu開閉状態から実効入力モードを再計算する関数です。
 * @details メニューを優先し、次に死亡状態でモードを決め、変更時は保持中の操作入力を破棄します。
 */
void ClientRuntime::RefreshInputMode()
{
    // メニュー中は生存状態よりUI操作を優先します。
    CLIENT_INPUT_MODE nextMode = CLIENT_INPUT_MODE::GAMEPLAY;
    if (isDebugGuiInputActive)
    {
        nextMode = CLIENT_INPUT_MODE::MENU;
    }
    else if (m_isMenuInputActive)
    {
        nextMode = CLIENT_INPUT_MODE::MENU;
    }
    else if (m_isLocalPlayerDead)
    {
        nextMode = CLIENT_INPUT_MODE::DEAD;
    }
    if (m_inputMode == nextMode)
    {
        return;
    }

    m_inputMode = nextMode;
    if (nextMode == CLIENT_INPUT_MODE::MENU)
    {
        m_localPlayerPrediction.PauseConfirmationTimer();
    }
    ClearPlayerActionInput();
    if (m_inputMode == CLIENT_INPUT_MODE::GAMEPLAY)
    {
        Logger::Info("[Input] Mode changed. Mode = Gameplay");
    }
    else if (m_inputMode == CLIENT_INPUT_MODE::DEAD)
    {
        Logger::Info("[Input] Mode changed. Mode = Dead");
    }
    else
    {
        Logger::Info("[Input] Mode changed. Mode = Menu");
    }
}

/**
 * @brief モード切替時に保持中のPlayer操作入力を破棄する関数です。
 * @details 移動量・ジャンプ・射撃・リロード・ADSを初期化し、モード切替後へ入力が持ち越されないようにします。
 */
void ClientRuntime::ClearPlayerActionInput()
{
    m_moveX = 0.0f;
    m_moveZ = 0.0f;
    m_isJumpRequested = false;
    m_isAttackRequested = false;
    m_isReloadRequested = false;
    m_isAimHeld = false;
    m_isCrouchHeld = false;
    m_isSprintHeld = false;
}
