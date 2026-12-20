#include "ClientRuntime.h"
#include "ClientRuntimeConstants.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include <imgui.h>
#include "02-Debug/Logger.h"
#include "08-Platform/DataPathResolver.h"
#include "HKGameShared/World/PlayerStateComponent.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "HKGameShared/World/GameCollisionLayers.h"
#include "HKGameShared/Physics/StaticFieldCollision.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"
#include "HKClientRuntime/Presentation/Player/Rendering/PlayerRendererComponent.h"
#include "10-Resource/ClipAttachmentStore.h"
#include "10-Resource/EditorModelHistoryStore.h"
#include "10-Resource/ModelCache.h"
#include "10-Resource/ModelPresentationStore.h"
#include "10-Resource/ResourcePaths.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "11-Component/02-Renderer/BoxRendererComponent.h"
#include "13-Render/Core/Model.h"
#include "13-Render/Core/SkinnedModelInstance.h"

#ifdef _DEBUG
#include "11-Component/01-Collider/02-Cube/CubeCollider3DComponent.h"
#endif

// プレイヤー素材・アニメーション・オフライン表示の管理。
using ClientRuntimeConstants::LOCAL_PREDICTION_CLIENT_ID;
using ClientRuntimeConstants::DEGREES_TO_RADIANS;

namespace
{
    constexpr float SPEED_SMOOTHING_SECONDS = 0.10f; //!< 方向速度を平滑化する時定数です。
    constexpr char AK74_MODEL_PATH[] = "Data/Models/Guns/ak74m/AK74.fbx";
    constexpr char DEFAULT_PLAYER_MODEL_PATH[] = "Data/Models/Characters/akai/Akai.fbx";
    constexpr float PRESENTATION_SCALE_MIN = 0.001f;
    constexpr float PRESENTATION_SCALE_MAX = 200.0f;

    // 既定Playerモデルのパスか確認する関数
    bool IsDefaultPlayerModelPath(const std::string& _modelPath)
    {
        return ResourcePaths::NormalizeKey(_modelPath)
            == ResourcePaths::NormalizeKey(DEFAULT_PLAYER_MODEL_PATH);
    }

    // Playerモデルの読み込み基準倍率を決定する関数
    float ResolvePlayerModelScaleBase(const std::string& _modelPath)
    {
        if (IsDefaultPlayerModelPath(_modelPath))
        {
            return PlayerPresentation::PLAYER_MODEL_SCALE;
        }
        return 1.0f;
    }

    // Playerモデルへ保存済みまたは自動の表示補正を適用する関数
    void ApplyPlayerModelPresentation(
        ModelRendererComponent& _renderer,
        const std::string& _modelPath,
        const ModelPresentationStore& _presentationStore)
    {
        if (const ModelPresentation* stored = _presentationStore.Find(_modelPath))
        {
            ModelPresentation presentation = *stored;
            if (IsDefaultPlayerModelPath(_modelPath))
            {
                // AkaiのY補正はCapsule寸法から決定する。
                presentation.m_positionOffset.y = PlayerPresentation::GetModelGroundOffset();
            }
            _renderer.SetPresentation(presentation);
            return;
        }

        if (IsDefaultPlayerModelPath(_modelPath))
        {
            _renderer.SetPresentation(ModelPresentation{
                Vector3{ 0.0f, PlayerPresentation::GetModelGroundOffset(), 0.0f },
                PlayerPresentation::PLAYER_MODEL_YAW_OFFSET_DEGREES,
                1.0f
            });
            return;
        }

        const std::shared_ptr<Model>& model = _renderer.GetModel();
        if (_renderer.IsSkinned()
            && model != nullptr
            && model->HasBounds()
            && model->FindBoneIndex("mixamorig:Hips") >= 0)
        {
            // 未設定の共有リグは実測全高からプレイヤー高さへ合わせる。
            const float baseHeight = (model->GetBoundsMax().y - model->GetBoundsMin().y)
                * model->GetScaleBase();
            if (std::isfinite(baseHeight) && baseHeight > 0.0001f)
            {
                const float scale = std::clamp(
                    PlayerBody::GetHeight() / baseHeight,
                    PRESENTATION_SCALE_MIN,
                    PRESENTATION_SCALE_MAX);
                _renderer.SetPresentation(ModelPresentation{
                    Vector3{ 0.0f, PlayerPresentation::GetModelGroundOffset()
                        - model->GetBoundsMin().y * model->GetScaleBase() * scale, 0.0f },
                    PlayerPresentation::PLAYER_MODEL_YAW_OFFSET_DEGREES,
                    scale
                });
                return;
            }
        }

        _renderer.SetPresentation(ModelPresentation{});
    }
    /**
     * @brief クリップ候補列をUIとログに表示する文字列へ変換します。
     * @param[in] _candidates フォールバック候補列です。
     * @return 矢印区切りのクリップ名です。
     */
    std::string FormatAnimationClipChain(
        const std::vector<std::string_view>& _candidates)
    {
        std::string result;
        for (std::size_t index = 0; index < _candidates.size(); ++index)
        {
            if (index > 0)
            {
                result += " -> ";
            }
            result += _candidates[index];
        }
        return result;
    }
}

/**
 * @brief ローカルプレイヤーを登録し、カメラの初期注視点をプレイヤー位置から設定する関数です。
 * @details 以前の予測対象を解除して新しいObjectIdを登録し、初期Transformとカメラ追従・視点表示を合わせます。
 * @param[in] _objectId 対象のGameObjectのIDです。
 */
void ClientRuntime::RegisterLocalPlayerObject(ObjectId _objectId)
{
    // ローカル予測用の固定ClientIdに結び付けるObjectを、新しく確定した自分のObjectへ切り替えます。
    m_simulation.UnregisterPlayerObject(LOCAL_PREDICTION_CLIENT_ID);
    m_simulation.RegisterPlayerObject(LOCAL_PREDICTION_CLIENT_ID, _objectId);
    m_localPlayerObjectId = _objectId;

    const GameObject* object = m_world.FindObject(_objectId);
    if (object != nullptr)
    {
        // 切り替え直後の補間が以前のObjectの位置から始まらないよう、直前状態も現在位置で初期化します。
        m_previousLocalPlayerTransform = object->GetTransform();
        m_previousLocalCrouchStep = GetPlayerMotionState(*object).m_crouchStep;
        m_hasPreviousLocalPlayerTransform = true;
    }

    if (!m_isHeadless)
    {
        if (object != nullptr)
        {
            // 描画側の位置と目線の高さからカメラを合わせ、自分のモデルの視点別表示も更新します。
            const Vector3& position = object->GetRenderTransform().m_position;
            m_renderSystem.GetCamera().SetTarget(DirectX::XMFLOAT3{
                position.x,
                position.y + PlayerPresentation::GetVisualViewOffset(GetVisualCrouchWeight(*object)),
                position.z
            });
            ApplyLocalPlayerViewMode();
        }
    }
}

/**
 * @brief 通信なしのHKGameプレイテスト用ローカルPlayerを生成します。
 * @param[in] _position Playerを配置するワールド座標です。
 * @param[in] _yawDegrees Playerの初期Yaw角度です。
 * @return Playerを生成できた場合はtrueを返します。生成済みの場合もtrueを返します。
 */
bool ClientRuntime::StartOfflinePlaySession(const Vector3& _position, float _yawDegrees)
{
    if (m_isHeadless || !m_renderSystem.IsInitialized())
    {
        return false;
    }

    if (IsValidObjectId(m_localPlayerObjectId)
        && m_world.FindObject(m_localPlayerObjectId) != nullptr)
    {
        m_isOfflinePlaySession = true;
        return true;
    }

    // モデルエディタで保存した付属設定とモデルソースを、次のオフラインプレイに反映する。
    m_clipAttachmentStore = ClipAttachmentStore{};
    const std::string gameModelPath = ResolveGameModelPath();
    ModelCache::Invalidate(
        DataPathResolver::Resolve(gameModelPath),
        ModelCache::LoadParams{ ResolvePlayerModelScaleBase(gameModelPath), true, false });

    GameObject* object = m_world.CreateObject();
    bool isPlayerInitialized = false;
    if (object != nullptr)
    {
        isPlayerInitialized = InitializePlayerState(*object, LOCAL_PREDICTION_CLIENT_ID);
    }
    if (!isPlayerInitialized)
    {
        if (object != nullptr)
        {
            object->Destroy();
        }
        Logger::Error("[ClientRuntime] Offline play player creation failed.");
        return false;
    }

    object->SetName("OfflineLocalPlayer");
    object->GetTransform().m_position = _position;
    object->GetTransform().m_rotation = Quaternion::CreateFromYawPitchRoll(
        _yawDegrees * DEGREES_TO_RADIANS,
        0.0f,
        0.0f);
    m_isOfflinePlaySession = true;
    SetupSnapshotObject(*object);
    RegisterLocalPlayerObject(object->GetId());
    m_isMatchStarted = true;
    m_isMatchEnded = false;
    m_matchRemainingMilliseconds = 5U * 60U * 1000U;
    m_isLocalPlayerDead = false;
    m_isMenuInputActive = false;
    RefreshInputMode();
    UpdateOfflinePlayerSnapshot();
    Logger::Info("[ClientRuntime] Offline play player created.");
    return true;
}

/**
 * @brief 保存済みのゲーム用モデルを解決し、利用できない場合はAkaiへ戻します。
 * @param[in] _modelHistoryPath 読み込むモデル履歴JSONです。省略時はゲームと共有するJSONを使用します。
 * @return 読み込み対象のモデルパスです。
 */
std::string ClientRuntime::ResolveGameModelPath(
    const std::filesystem::path& _modelHistoryPath)
{
    const EditorModelHistoryStore history(_modelHistoryPath);
    const std::string& selectedPath = history.GetGameModelPath();
    std::error_code errorCode;
    bool isSelectedFileValid = false;
    if (!selectedPath.empty())
    {
        isSelectedFileValid = std::filesystem::is_regular_file(DataPathResolver::Resolve(selectedPath), errorCode);
    }
    if (isSelectedFileValid && !errorCode)
    {
        return selectedPath;
    }
    return DEFAULT_PLAYER_MODEL_PATH;
}

/**
 * @brief 通信なしのHKGameプレイテスト用ローカルPlayerを破棄します。
 */
void ClientRuntime::StopOfflinePlaySession()
{
    if (!m_isOfflinePlaySession)
    {
        return;
    }

    m_simulation.UnregisterPlayerObject(LOCAL_PREDICTION_CLIENT_ID);
    if (IsValidObjectId(m_localPlayerObjectId))
    {
        m_world.DestroyObject(m_localPlayerObjectId);
    }
    m_localPlayerObjectId = INVALID_OBJECT_ID;
    m_localPlayerServerObjectId = INVALID_OBJECT_ID;
    m_localPlayerSnapshot.reset();
    SetBotControlled(false);
    m_isOfflinePlaySession = false;
    m_isMatchStarted = false;
    m_isMatchEnded = false;
    m_matchRemainingMilliseconds = 0;
    m_isLocalPlayerDead = false;
    m_isCameraFollowEnabled = true;
    m_isFreeCameraMode = false;
    RefreshInputMode();
    Logger::Info("[ClientRuntime] Offline play player destroyed.");
}

/**
 * @brief ローカルPlayerへカメラを追従させるか設定します。
 * @param[in] _isEnabled 追従する場合はtrue、自由カメラにする場合はfalseです。
 */
void ClientRuntime::SetCameraFollowEnabled(bool _isEnabled)
{
    m_isCameraFollowEnabled = _isEnabled;
}

/**
 * @brief カメラ自由移動入力を有効にします。
 * @param[in] _isEnabled 有効にする場合はtrueです。俯瞰プレイではtrueを指定します。
 */
void ClientRuntime::SetFreeCameraMode(bool _isEnabled)
{
    m_isFreeCameraMode = _isEnabled;
}

/**
 * @brief 現在のカメラ視点に合わせてローカルPlayerの表示を更新します。
 */
void ClientRuntime::RefreshLocalPlayerViewMode()
{
    ApplyLocalPlayerViewMode();
}

/**
 * @brief オフラインプレイ中のPlayerStateをHUD用Snapshotへ反映します。
 */
void ClientRuntime::UpdateOfflinePlayerSnapshot()
{
    GameObject* object = m_world.FindObject(m_localPlayerObjectId);
    const PlayerState* state = nullptr;
    if (object != nullptr)
    {
        state = GetPlayerState(*object);
    }
    if (object == nullptr || state == nullptr)
    {
        return;
    }

    PlayerStateSnapshot snapshot;
    snapshot.m_clientIdValue = state->m_clientIdValue;
    snapshot.m_objectIdValue = object->GetId();
    snapshot.m_position = object->GetRenderTransform().m_position;
    snapshot.m_aimYawDegrees = state->m_aimYawDegrees;
    snapshot.m_aimPitchDegrees = state->m_aimPitchDegrees;
    snapshot.m_hp = state->m_hp;
    snapshot.m_lifeState = state->m_lifeState;
    snapshot.m_currentAmmo = state->m_currentAmmo;
    snapshot.m_isReloading = state->m_isReloading;
    snapshot.m_isAiming = state->m_isAiming;
    snapshot.m_killCount = state->m_killCount;
    snapshot.m_deathCount = state->m_deathCount;
    snapshot.m_isMatchWinner = state->m_isMatchWinner;
    snapshot.m_verticalVelocity = GetPlayerMotionState(*object).m_verticalVelocity;
    snapshot.m_isGrounded = GetPlayerMotionState(*object).m_isGrounded;
    snapshot.m_isCrouching = GetPlayerMotionState(*object).m_isCrouching;
    snapshot.m_crouchStep = static_cast<std::uint8_t>(GetPlayerMotionState(*object).m_crouchStep);
    snapshot.m_isSprinting = GetPlayerMotionState(*object).m_isSprinting;
    m_localPlayerSnapshot = snapshot;
}

/**
 * @brief 接続前に表示素材を読み込み、読み込みの区切りでウィンドウと画面を更新します。
 * @details 未準備のモデルと付属素材を読み込み、処理の区切りでウィンドウと待機画面を更新して受信時の読み込みを減らします。
 * @return ウィンドウが閉じられていなければtrueです。モデル失敗時は従来どおり箱で表示します。
 */
bool ClientRuntime::PreparePlayerAssets()
{
    if (m_isHeadless || (m_preparedPlayerRenderer && m_preparedPlayerRenderer->GetModel()))
    {
        return true;
    }

    m_isPreparingPlayerAssets = true;
    bool isWindowOpen = true;
    const auto started = std::chrono::steady_clock::now();
    // 接続開始前の同期読み込み中も、素材の読み込みの区切りでウィンドウ操作と待機画面を処理します。
    const auto progress = [this, &isWindowOpen]()
    {
        if (!isWindowOpen)
        {
            return;
        }
        isWindowOpen = m_windowSystem.ProcessMessages();
        if (isWindowOpen)
        {
            Render();
        }
    };
    progress();
    auto prepared = std::make_shared<ModelRendererComponent>();
    (void)LoadPlayerPresentation(*prepared, progress);
    progress();
    // Snapshotからプレイヤーを生成するときに再利用できるよう、読み込み済みの描画素材を保持します。
    m_preparedPlayerRenderer = std::move(prepared);
    m_isPreparingPlayerAssets = false;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    Logger::Info("[ClientRuntime] Player assets prepared before handshake. Milliseconds = "
        + std::to_string(elapsed.count()));
    // 読み込み失敗時は代替形状で続行し、ウィンドウが閉じられた場合だけ接続開始を中止します。
    if (!isWindowOpen)
    {
        RequestQuit();
    }
    return isWindowOpen;
}

/**
 * @brief プレイヤーの選択モデルを読み込み、失敗時は既定モデルへ切り替えます。
 * @param[in,out] _renderer 表示素材の読み込み先です。
 * @param[in] _progress 読み込みの区切りで実行する画面更新です。
 * @return モデルを読み込めた場合はtrueです。
 */
bool ClientRuntime::LoadPlayerPresentation(
    ModelRendererComponent& _renderer, const std::function<void()>& _progress)
{
    std::string modelPath = ResolveGameModelPath();
    bool isLoaded = _renderer.Load(modelPath, ResolvePlayerModelScaleBase(modelPath),
        true, false, true, PlayerAnimationResolver::PLAYER_CLIP_NAMES, _progress);
    if (!isLoaded && !IsDefaultPlayerModelPath(modelPath))
    {
        modelPath = DEFAULT_PLAYER_MODEL_PATH;
        ModelCache::Invalidate(DataPathResolver::Resolve(modelPath),
            ModelCache::LoadParams{ PlayerPresentation::PLAYER_MODEL_SCALE, true, false });
        isLoaded = _renderer.Load(modelPath, PlayerPresentation::PLAYER_MODEL_SCALE,
            true, false, true, PlayerAnimationResolver::PLAYER_CLIP_NAMES, _progress);
        if (isLoaded)
        {
            Logger::Warning("[ClientRuntime] Selected game model load failed. Akai fallback is used.");
        }
    }
    if (!isLoaded)
    {
        return false;
    }
    ApplyPlayerModelPresentation(_renderer, modelPath, ModelPresentationStore{});
    if (_progress)
    {
        _progress();
    }
    (void)_renderer.AddAttachment("Weapon", AK74_MODEL_PATH, "mixamorig:RightHand");
    if (_progress)
    {
        _progress();
    }
    return true;
}

/**
 * @brief Snapshotから生成したGameObjectへ描画Componentを追加します。
 * @details プレイヤーには準備済みモデルを共有して設定し、読み込めなければ代替形状、それ以外には箱の描画を追加します。
 * @param[in,out] _object 初期化するGameObjectです。
 */
void ClientRuntime::SetupSnapshotObject(GameObject& _object)
{
    const bool isPlayer = HasPlayerState(_object);
    if (isPlayer)
    {
        // プレイヤーの固定表示定義はSnapshotへ載せず、生成時に一度だけ適用します。
        _object.GetTransform().m_scale = PlayerPresentation::SCALE;
    }

    if (m_isHeadless)
    {
        return;
    }

#ifdef _DEBUG
    if (isPlayer)
    {
        auto* collider = _object.AddComponent<CubeCollider3DComponent>();
        if (collider != nullptr)
        {
            collider->SetHalfExtents(Vector3{
                PlayerBody::GetRadius(),
                PlayerBody::GetHalfHeight(),
                PlayerBody::GetRadius()
            });
            collider->SetCollisionLayer(GameCollisionLayer::Player);
            // 表示専用Colliderはクライアント予測の押し戻しへ参加させません。
            m_world.CollisionSystem().Unregister(collider);
        }
    }
#endif

    // プレイヤーはモデル、一般対象は箱の描画を選び、モデルを用意できない場合はプレイヤー用の代替形状へ戻します。
    RendererComponent* renderer = nullptr;
    if (isPlayer)
    {
        ModelRendererComponent* modelRenderer = _object.AddComponent<ModelRendererComponent>();
        bool isModelReady = false;
        if (modelRenderer != nullptr)
        {
            if (!m_isOfflinePlaySession && m_preparedPlayerRenderer)
            {
                // 受信処理中はファイルを読まず、接続前に準備した素材と各個体の再生状態を分けます。
                modelRenderer->ShareLoadedResources(*m_preparedPlayerRenderer);
                isModelReady = modelRenderer->GetModel() != nullptr;
            }
            else
            {
                isModelReady = LoadPlayerPresentation(*modelRenderer);
            }
        }
        if (isModelReady)
        {
            _object.GetTransform().m_scale = Vector3{ 1.0f, 1.0f, 1.0f };
            renderer = modelRenderer;
        }
        if (renderer == nullptr)
        {
            Logger::Warning("[ClientRuntime] Player model load failed. Player box fallback is used.");
            renderer = _object.AddComponent<PlayerRendererComponent>();
        }
    }
    else
    {
        renderer = _object.AddComponent<BoxRendererComponent>();
    }

    if (renderer == nullptr)
    {
        return;
    }

    // モデルには白を掛けて元の材質色を保ち、識別用の水色は代替プリミティブだけに使います。
    if (dynamic_cast<ModelRendererComponent*>(renderer) != nullptr)
    {
        renderer->SetColor(1.0f, 1.0f, 1.0f);
    }
    else
    {
        renderer->SetColor(0.3f, 0.7f, 1.0f);
    }
}

// 再生クリップに応じて付属モデルの表示とモデルを更新する関数
void ClientRuntime::ApplyClipAttachment(
    ModelRendererComponent& _renderer,
    PlayerAnimationState& _state,
    std::string_view _clip)
{
    ModelRendererComponent::Attachment* attachment =
        _renderer.FindAttachment("Weapon");
    if (attachment == nullptr)
    {
        return;
    }

    if (!_state.m_hasDefaultWeaponPose)
    {
        _state.m_defaultWeaponPose = _renderer.GetAttachmentPose("Weapon");
        _state.m_hasDefaultWeaponPose = true;
    }
    if (_state.m_appliedWeaponPoseClip == _clip)
    {
        return;
    }
    if (_state.m_defaultWeaponModelPath.empty())
    {
        _state.m_defaultWeaponModelPath = attachment->m_modelPath;
    }

    const std::string clipName(_clip);
    const auto* setting = m_clipAttachmentStore.Find(_renderer.GetSourcePath(), "Weapon", clipName);
    const ClipAttachmentResolver::ClipAttachmentDecision decision =
        ClipAttachmentResolver::Resolve(
            setting,
            PlayerAnimationResolver::IsWeaponVisibleClip(_clip),
            _state.m_defaultWeaponModelPath,
            _state.m_defaultWeaponPose);
    _renderer.ApplyAttachmentPose("Weapon", decision.m_pose);
    _state.m_appliedWeaponPoseClip = clipName;
    _renderer.SetAttachmentVisible("Weapon", decision.m_isVisible);
    if (decision.m_isVisible
        && !decision.m_modelPath.empty()
        && attachment->m_modelPath != decision.m_modelPath)
    {
        (void)_renderer.SetAttachmentModel("Weapon", decision.m_modelPath);
    }
    attachment->m_leftPalmContact = setting && attachment->m_modelPath == decision.m_modelPath
        ? setting->m_leftPalmContact : std::nullopt;
    attachment->m_aim.reset();
    if (attachment->m_leftPalmContact
        && ResourcePaths::NormalizeKey(attachment->m_modelPath) == ResourcePaths::NormalizeKey(AK74_MODEL_PATH))
    {
        // AK74のベイク後の銃身軸と、右手が握るグリップの中心です。
        attachment->m_aim.emplace(ModelRendererComponent::AttachmentAim{
            Vector3{0, 0, -1}, Vector3{0, -0.018f, 0.003f}});
    }
}

/**
 * @brief ClientIdに対応するプレイヤーGameObjectを検索する関数です。
 * @details ワールドの有効なPlayerStateを走査し、ClientIdが一致する最初のオブジェクトを返します。
 * @param[in] _clientId 検索するプレイヤーのClientIdです。
 * @return 対応するGameObject、見つからない場合はnullptrです。
 */
GameObject* ClientRuntime::FindPlayerObject(ClientId _clientId)
{
    GameObject* foundObject = nullptr;
    m_world.ForEachObject(
        [_clientId, &foundObject](GameObject& _object)
        {
            if (foundObject != nullptr)
            {
                return;
            }

            const PlayerState* playerState = GetPlayerState(_object);
            if (playerState != nullptr && playerState->m_clientIdValue == _clientId)
            {
                foundObject = &_object;
            }
        });
    return foundObject;
}

/**
 * @brief 指定プレイヤーへ単発アニメーションを再生する関数です。
 * @details 発砲は移動を保った構え、被弾は専用クリップを使います。被弾中の発砲は開始せずfalseを返します。
 * @param[in,out] _object 再生対象のプレイヤーGameObjectです。
 * @param[in] _actionType 再生する単発アクション種別です。
 * @return アニメーション再生を開始できた場合はtrueです。
 */
bool ClientRuntime::PlayPlayerAction(
    GameObject& _object,
    PLAYER_ACTION_TYPE _actionType)
{
    ModelRendererComponent* renderer =
        _object.GetComponent<ModelRendererComponent>();
    if (renderer == nullptr || !renderer->IsSkinned())
    {
        return false;
    }

    PlayerAnimationState& state = m_playerAnimationStates[_object.GetId()];
    if (_actionType == PLAYER_ACTION_TYPE::FIRE && state.m_isHitActionPlaying)
    {
        // 被弾を発砲で中断せず、呼び出し元が次のフレームへ再度処理します。
        return false;
    }

    if (_actionType == PLAYER_ACTION_TYPE::FIRE)
    {
        // 連射時にも歩行の位相をリセットしません。ADSの移動速度と視野角は変更しません。
        state.m_firePoseSeconds = 0.18f;
        return true;
    }
    state.m_firePoseSeconds = 0.0f;
    const char* actionClip = "Hit";
    if (!renderer->PlayClip(actionClip, false))
    {
        return false;
    }

    state.m_isActionPlaying = true;
    state.m_isHitActionPlaying = _actionType == PLAYER_ACTION_TYPE::HIT;
    ApplyClipAttachment(*renderer, state, actionClip);
    return true;
}

/**
 * @brief 表示Tickに到達した受信アクションと自分の予測アクションを再生する関数です。
 * @details 他者はSnapshot再生Tick、自分は推定サーバーTickで通知を取り出し、対象未生成や被弾中の発砲は再登録します。
 */
void ClientRuntime::ProcessQueuedPlayerActions()
{
    const auto processQueue = [this](
        PlayerActionQueue& _queue,
        double _renderTick)
    {
        // 表示Tickに達した通知だけを取り出し、対象がまだ生成されていない場合や被弾中の発砲は次回へ保留します。
        std::vector<PlayerActionEvent> deferredEvents;
        PlayerActionEvent action;
        while (_queue.TryPopReady(_renderTick, action))
        {
            GameObject* object = FindPlayerObject(action.m_playerClientId);
            if (object == nullptr)
            {
                deferredEvents.push_back(action);
                continue;
            }

            PlayerAnimationState& state =
                m_playerAnimationStates[object->GetId()];
            if (action.m_type == PLAYER_ACTION_TYPE::FIRE
                && state.m_isHitActionPlaying)
            {
                deferredEvents.push_back(action);
                continue;
            }

            (void)PlayPlayerAction(*object, action.m_type);
        }

        // 保留した通知は取り出しループの後で戻し、同じフレーム内で取り出しと再登録を繰り返さないようにします。
        for (const PlayerActionEvent& deferredEvent : deferredEvents)
        {
            _queue.Enqueue(deferredEvent);
        }
    };

    // 他者は遅らせたSnapshot再生Tick、自分は推定サーバーTickを使い、それぞれの描画位置と動作をそろえます。
    processQueue(
        m_playerActionQueue,
        m_snapshotApplier.GetPlaybackTick());

    double localRenderTick = 0.0;
    if (m_connection.has_value())
    {
        localRenderTick = static_cast<double>(m_connection->GetEstimatedServerTick());
    }
    else
    {
        localRenderTick = static_cast<double>(m_simulation.GetCurrentTick());
    }
    processQueue(m_localActionQueue, localRenderTick);
}

// 視点や名前表示は同じフレームで計算した姿勢を参照し、補間の時計を進めません。
float ClientRuntime::GetVisualCrouchWeight(const GameObject& object) const
{
    const auto state = m_playerAnimationStates.find(object.GetId());
    if (state != m_playerAnimationStates.end() && state->second.m_crouch.phase >= 0.0f)
        return state->second.m_crouch.Weight();
    return PlayerBody::CrouchWeight(GetPlayerMotionState(object).m_crouchStep);
}

/**
 * @brief 補間後表示位置と同期済み状態からプレイヤーアニメーションを更新します。
 * @details 補間後の移動速度・向きと同期した生存・接地・照準状態から動作を選び、単発通知や足音も更新します。
 * @param[in] _deltaTime 経過秒数です。
 */
void ClientRuntime::UpdatePlayerAnimations(float _deltaTime)
{
    float safeDeltaTime = 0.0001f;
    if (std::isfinite(_deltaTime) && _deltaTime > 0.0001f)
    {
        safeDeltaTime = _deltaTime;
    }
    ProcessQueuedPlayerActions();
    // 退出・破棄済みプレイヤーの再生状態をセッション内へ残さないようにします。
    std::erase_if(m_playerAnimationStates, [this](const auto& _entry)
        {
            return m_world.FindObject(_entry.first) == nullptr;
        });
    // 診断用: 他プレイヤーの浮き調査のため、2秒ごとに位置と足元補正をログへ出します。
    static float s_diagnosticTimer = 0.0f;
    s_diagnosticTimer += safeDeltaTime;
    const bool shouldLogDiagnostic = s_diagnosticTimer >= 2.0f;
    if (shouldLogDiagnostic)
    {
        s_diagnosticTimer = 0.0f;
    }
    m_world.ForEachObject(
        [this, safeDeltaTime, shouldLogDiagnostic](GameObject& _object)
        {
            PlayerState* playerState = GetPlayerState(_object);
            if (!playerState) return;
            PlayerAnimationState& state = m_playerAnimationStates[_object.GetId()];
            PlayerMotionState motionState = GetPlayerMotionState(_object);
            // 判定と同じ進行度を位置と同じ時刻で描画し、二重に遅延させないようにします。
            float step = motionState.m_crouchStep;
            if (_object.GetId() == m_localPlayerObjectId && m_hasPreviousLocalPlayerTransform && !m_isMatchPaused)
                step = std::lerp(m_previousLocalCrouchStep, step, GetTimeSystem().GetFixedUpdateAlpha());
            state.m_crouch.phase = step / BattleProtocolContract::CrouchTicks;
            const float weight = state.m_crouch.Weight();
            ModelRendererComponent* renderer = _object.GetComponent<ModelRendererComponent>();
            // 読み込み失敗時は空のモデル部品と代替ボックスが同じオブジェクトに残ります。
            if (!renderer || !renderer->GetModel())
            {
                if (auto* box = _object.GetComponent<PlayerRendererComponent>()) box->SetCrouchWeight(weight);
                return;
            }
            if (!renderer->IsSkinned())
            {
                // 骨格を持たない代替モデルも立位のまま遮蔽からはみ出さないようにします。
                auto presentation = renderer->GetPresentation();
                presentation.m_heightScale = PlayerPresentation::GetVisualHalfHeight(weight) / PlayerBody::GetHalfHeight();
                renderer->SetPresentation(presentation);
                return;
            }

            const Vector3 currentPosition = _object.GetRenderTransform().m_position;
            if (shouldLogDiagnostic)
            {
                const Vector3& logicalPosition = _object.GetTransform().m_position;
                const Vector3& scale = _object.GetRenderTransform().m_scale;
                const ModelPresentation& presentation = renderer->GetPresentation();
                Logger::Info(
                    "[FloatDiag] ObjectId = " + std::to_string(_object.GetId())
                    + ", Local = " + (_object.GetId() == m_localPlayerObjectId ? "1" : "0")
                    + ", RenderY = " + std::to_string(currentPosition.y)
                    + ", LogicalY = " + std::to_string(logicalPosition.y)
                    + ", ScaleY = " + std::to_string(scale.y)
                    + ", PresOffsetY = " + std::to_string(presentation.m_positionOffset.y)
                    + ", PresScale = " + std::to_string(presentation.m_uniformScale)
                    + ", Model = " + renderer->GetSourcePath()
                    + ", GroundOffset = " + std::to_string(PlayerPresentation::GetModelGroundOffset())
                    + ", HalfHeight = " + std::to_string(PlayerBody::GetHalfHeight()));
            }
            float horizontalSpeed = 0.0f;
            float rawForwardSpeed = 0.0f;
            float rawStrafeSpeed = 0.0f;
            float horizontalDistance = 0.0f;
            Vector3 renderMovement{};
            const bool hasPreviousPosition = state.m_hasPreviousPosition;
            // 描画位置の差を照準Yaw基準の前後・左右速度へ変換し、速度を平滑化して歩行方向の急な切替を抑えます。
            if (state.m_hasPreviousPosition)
            {
                const Vector3 difference = currentPosition - state.m_previousRenderPosition;
                renderMovement = difference;
                horizontalDistance = std::sqrt(difference.x * difference.x + difference.z * difference.z);
                const float yawRadians = playerState->m_aimYawDegrees * DEGREES_TO_RADIANS;
                const float sinYaw = std::sin(yawRadians);
                const float cosYaw = std::cos(yawRadians);
                rawForwardSpeed = (difference.x * sinYaw + difference.z * cosYaw)
                    / safeDeltaTime;
                rawStrafeSpeed = (difference.x * cosYaw - difference.z * sinYaw)
                    / safeDeltaTime;
                const float smoothingRatio = std::clamp(
                    safeDeltaTime / SPEED_SMOOTHING_SECONDS, 0.0f, 1.0f);
                state.m_smoothedForwardSpeed +=
                    (rawForwardSpeed - state.m_smoothedForwardSpeed) * smoothingRatio;
                state.m_smoothedStrafeSpeed +=
                    (rawStrafeSpeed - state.m_smoothedStrafeSpeed) * smoothingRatio;
            }
            else
            {
                state.m_smoothedForwardSpeed = 0.0f;
                state.m_smoothedStrafeSpeed = 0.0f;
            }
            horizontalSpeed = std::sqrt(
                state.m_smoothedForwardSpeed * state.m_smoothedForwardSpeed
                + state.m_smoothedStrafeSpeed * state.m_smoothedStrafeSpeed);
            state.m_previousRenderPosition = currentPosition;
            state.m_hasPreviousPosition = true;

            SkinnedModelInstance* skin = renderer->Skin();
            if (skin == nullptr)
            {
                return;
            }
            // モデル表示のYaw補正を戻し、見た目の右軸をスケルトン空間へ変換します。
            const Vector3 modelRight = Vector3::TransformNormal(
                Vector3{ 1.0f, 0.0f, 0.0f },
                DirectX::SimpleMath::Matrix::CreateRotationY(
                    -renderer->GetPresentation().m_yawOffsetDegrees * DEGREES_TO_RADIANS));
            float aimYawDegrees = playerState->m_aimYawDegrees;
            if (playerState->m_lifeState != PLAYER_LIFE_STATE::ALIVE || playerState->m_isReloading || motionState.m_isSprinting)
                state.m_firePoseSeconds = 0.0f;
            const bool showAim = playerState->m_isAiming || state.m_firePoseSeconds > 0.0f;
            if (!m_isMatchPaused)
                state.m_firePoseSeconds = (std::max)(0.0f, state.m_firePoseSeconds - safeDeltaTime);
            float aimPitchDegrees = 0.0f;
            if (playerState->m_lifeState == PLAYER_LIFE_STATE::ALIVE)
            {
                aimPitchDegrees = playerState->m_aimPitchDegrees;
                if (showAim && m_connection && _object.GetId() != m_localPlayerObjectId)
                {
                    // 他プレイヤーは位置と同じ再生時刻の照準を使います。
                    m_snapshotApplier.TryGetPlaybackPlayerAim(playerState->m_clientIdValue, aimYawDegrees, aimPitchDegrees);
                }
            }
            skin->SetUpperBodyAimPitchDegrees(aimPitchDegrees, modelRight);
            // 一部の専用クリップだけを持つモデルでも、実際に選んだ動作に応じて補正します。
            const auto applyPosture = [&](std::string_view clip)
            {
                auto presentation = renderer->GetPresentation();
                const float ikWeight = PlayerAnimationResolver::ResolveCrouchIKWeight(
                    weight, motionState.m_isGrounded, state.m_jumpAnimation.m_phase, clip);
                presentation.m_heightScale = skin->SetCrouchWeight(ikWeight)
                    ? 1.0f : PlayerPresentation::GetVisualHalfHeight(ikWeight) / PlayerBody::GetHalfHeight();
                renderer->SetPresentation(presentation);
            };
            // 差分Snapshotには他プレイヤーの接地情報がないため、表示位置と静的マップから描画用に推定します。
            if (m_connection.has_value())
            {
                if (_object.GetId() != m_localPlayerObjectId)
                {
                    const StaticFieldCollision& field = m_simulation.GetStaticFieldCollision();
                    const bool isGroundProbeAvailable = field.GetColliderCount() > 0;
                    bool isGroundDetected = false;
                    if (isGroundProbeAvailable)
                    {
                        const PlayerMovementCollisionResult groundProbe =
                            field.ResolvePlayerMovementWithState(currentPosition, Vector3{}, motionState.m_crouchStep);
                        isGroundDetected = groundProbe.m_isGrounded;
                    }
                    PlayerAnimationResolver::EstimateRemoteMotion(
                        state.m_remoteMotionEstimate, renderMovement.y, renderMovement.Length(),
                        safeDeltaTime, hasPreviousPosition, isGroundProbeAvailable, isGroundDetected);
                    motionState.m_isGrounded = state.m_remoteMotionEstimate.isGrounded;
                    motionState.m_verticalVelocity = state.m_remoteMotionEstimate.verticalVelocity;
                    motionState.m_isInitialized = state.m_remoteMotionEstimate.isInitialized;
                }
            }
            // 接地・上下速度と再生完了を使い、離陸・落下・着地の段階を更新します。
            const PLAYER_JUMP_ANIMATION_PHASE previousJumpPhase = state.m_jumpAnimation.m_phase;
            const bool isPhaseClipFinished = skin->IsFinished()
                && ((previousJumpPhase == PLAYER_JUMP_ANIMATION_PHASE::JUMP && skin->GetCurrentClipName() == "Jump")
                    || (previousJumpPhase == PLAYER_JUMP_ANIMATION_PHASE::LAND && skin->GetCurrentClipName() == "Land"));
            PlayerAnimationResolver::AdvanceJumpAnimation(
                state.m_jumpAnimation, safeDeltaTime, motionState.m_isInitialized,
                playerState->m_lifeState == PLAYER_LIFE_STATE::ALIVE,
                motionState.m_isGrounded, motionState.m_verticalVelocity, isPhaseClipFinished,
                renderer->GetModel()->FindClip("Land") != nullptr);
            // 試合進行中の生存者だけ、ジャンプ段階の変化と実際の表示移動距離からジャンプ音・足音を鳴らします。
            if (!m_isMatchPaused && playerState->m_lifeState == PLAYER_LIFE_STATE::ALIVE)
            {
                if (previousJumpPhase != state.m_jumpAnimation.m_phase)
                {
                    if (state.m_jumpAnimation.m_phase == PLAYER_JUMP_ANIMATION_PHASE::JUMP)
                    {
                        m_clientAudio.PlayAt(GAME_SOUND::JUMP, currentPosition, 0.8f);
                    }
                    else if (state.m_jumpAnimation.m_phase == PLAYER_JUMP_ANIMATION_PHASE::LAND)
                    {
                        m_clientAudio.PlayAt(GAME_SOUND::LAND, currentPosition, 0.9f);
                    }
                }
                GAME_SOUND footstep = GAME_SOUND::FOOTSTEP_A;
                bool isFootstepReady = false;
                if (motionState.m_isInitialized)
                {
                    isFootstepReady = AdvanceFootstep(state.m_footstep, horizontalDistance, motionState.m_isGrounded, footstep);
                }
                if (isFootstepReady)
                {
                    const float volume = motionState.m_isCrouching ? 0.12f : motionState.m_isSprinting ? 0.9f
                        : playerState->m_isAiming ? 0.32f : 0.55f;
                    m_clientAudio.PlayAt(footstep, currentPosition, volume, 0.08f);
                }
            }
            // 死亡へ移る場合を除き、再生中の被弾動作が終わるまでは移動アニメーションで上書きしません。
            if (state.m_isActionPlaying && playerState->m_lifeState != PLAYER_LIFE_STATE::DEAD)
            {
                if (!skin->IsFinished())
                {
                    applyPosture(skin->GetCurrentClipName());
                    return;
                }
                state.m_isActionPlaying = false;
                state.m_isHitActionPlaying = false;
            }

            // 生存・照準・リロード・補間後の移動をまとめ、現在の状態に合うクリップとループ設定を選びます。
            const PlayerAnimOutput output = PlayerAnimationResolver::Resolve(PlayerAnimInput{
                .m_isMotionInitialized = motionState.m_isInitialized,
                .m_horizontalSpeed = horizontalSpeed,
                .m_isGrounded = motionState.m_isGrounded,
                .m_verticalVelocity = motionState.m_verticalVelocity,
                .m_lifeState = playerState->m_lifeState,
                .m_isReloading = playerState->m_isReloading,
                .m_previousClip = skin->GetCurrentClipName(),
                .m_isAiming = showAim,
                .m_isCrouching = motionState.m_isCrouching,
                .m_forwardSpeed = state.m_smoothedForwardSpeed,
                .m_strafeSpeed = state.m_smoothedStrafeSpeed,
                .m_jumpPhase = state.m_jumpAnimation.m_phase
            });

            // 要求クリップがモデルにない場合は代替候補を順に探し、同じ不足の警告を繰り返さないよう記録します。
            const std::vector<std::string_view> fallbackChain =
                PlayerAnimationResolver::BuildFallbackChain(output.m_clip);
            std::string desiredClip;
            for (const std::string_view candidate : fallbackChain)
            {
                if (renderer->GetModel()->FindClip(std::string(candidate)) != nullptr)
                {
                    desiredClip = candidate;
                    break;
                }
            }
            applyPosture(desiredClip.empty() ? skin->GetCurrentClipName() : desiredClip);
            if (desiredClip.empty())
            {
                const std::string warningKey =
                    renderer->GetSourcePath() + ':' + std::string(output.m_clip);
                if (m_missingAnimationClipWarnings.insert(warningKey).second)
                {
                    Logger::Warning(
                        "[ClientRuntime] Animation clip chain has no available clip. Chain = "
                        + FormatAnimationClipChain(fallbackChain));
                }
                renderer->SetAttachmentVisible("Weapon", false);
                return;
            }
            if (desiredClip != output.m_clip)
            {
                const std::string warningKey =
                    renderer->GetSourcePath() + ':' + std::string(output.m_clip);
                if (m_missingAnimationClipWarnings.insert(warningKey).second)
                {
                    Logger::Warning(
                        "[ClientRuntime] Animation clip is missing. Fallback chain = "
                        + FormatAnimationClipChain(fallbackChain)
                        + ", selected = " + desiredClip);
                }
            }
            ApplyClipAttachment(*renderer, state, desiredClip);
            if (auto* weapon = renderer->FindAttachment("Weapon"); weapon && weapon->m_aim)
            {
                weapon->m_aim->m_worldDirection = showAim
                    ? PlayerPresentation::MakeAimDirection(aimYawDegrees, aimPitchDegrees) : Vector3{};
            }
            if (desiredClip != skin->GetCurrentClipName())
            {
                const char* groundedLabel = "0";
                if (motionState.m_isGrounded)
                {
                    groundedLabel = "1";
                }
                const char* reloadingLabel = "0";
                if (playerState->m_isReloading)
                {
                    reloadingLabel = "1";
                }
                // クリップ切り替えが多発するとループ再生が細切れに見えるため、
                // 切り替えの契機を追えるようにします。
                Logger::Info(
                    "[ClientRuntime] Animation clip changed. ObjectId = "
                    + std::to_string(_object.GetId())
                    + ", From = " + skin->GetCurrentClipName()
                    + ", To = " + desiredClip
                    + ", Speed = " + std::to_string(horizontalSpeed)
                    + ", Forward = " + std::to_string(state.m_smoothedForwardSpeed)
                    + ", Strafe = " + std::to_string(state.m_smoothedStrafeSpeed)
                    + ", Grounded = " + groundedLabel
                    + ", Reloading = " + reloadingLabel);
            }
            // 新しいジャンプ・着地は同名クリップでも再開し、それ以外の遷移はクロスフェードでつなぎます。
            const bool isNewOneShot = previousJumpPhase != state.m_jumpAnimation.m_phase
                && (state.m_jumpAnimation.m_phase == PLAYER_JUMP_ANIMATION_PHASE::JUMP
                    || state.m_jumpAnimation.m_phase == PLAYER_JUMP_ANIMATION_PHASE::LAND);
            const PlayerAnimPlayback playback = PlayerAnimationResolver::ResolvePlayback(
                output.m_clip, desiredClip, renderer->GetModel()->FindClip(desiredClip)->m_durationSeconds,
                motionState.m_isGrounded && motionState.m_isSprinting);
            if (isNewOneShot && desiredClip == output.m_clip && desiredClip == skin->GetCurrentClipName())
            {
                renderer->PlayClip(desiredClip, false, playback.m_startTimeSeconds, playback.m_clipSpeed);
            }
            else
            {
                bool shouldLoop = true;
                if (desiredClip == output.m_clip)
                {
                    shouldLoop = output.m_loop;
                }
                renderer->CrossFadeTo(desiredClip, shouldLoop,
                    playback.m_blendSeconds, playback.m_startTimeSeconds, playback.m_clipSpeed);
            }
        });
}

/**
 * @brief 現在のカメラ視点に合わせてローカルプレイヤーの表示状態を更新します。
 */
void ClientRuntime::ApplyLocalPlayerViewMode()
{
    GameObject* localPlayerObject = m_world.FindObject(m_localPlayerObjectId);
    if (localPlayerObject == nullptr)
    {
        return;
    }

    RendererComponent* renderer = localPlayerObject->GetComponent<RendererComponent>();
    if (renderer == nullptr)
    {
        return;
    }

    const PlayerState* playerState = GetPlayerState(*localPlayerObject);
    renderer->SetEnabled(
        playerState != nullptr
        && playerState->m_lifeState == PLAYER_LIFE_STATE::ALIVE
        && m_renderSystem.GetCamera().GetViewMode() == CAMERA_VIEW_MODE::THIRD_PERSON);
}
