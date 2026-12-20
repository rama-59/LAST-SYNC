#include "AnimationEditorSystem.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string_view>
#include <utility>

#include "AnimationEditorSystemInternal.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "13-Render/Core/Model.h"
#include "13-Render/Core/SkinnedModelInstance.h"
#include "99-ThirdParty/Include/imgui/imgui.h"
#include "05-Input/KeyboardInput.h"
#include "08-Platform/WindowSystem.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/ModelCache.h"
#include "10-Resource/ModelPresentationStore.h"
#include "10-Resource/ResourcePaths.h"
#include "13-Render/Core/Geometory.h"
#include "13-Render/RenderSystem.h"
#include "13-Render/Camera/SceneCamera.h"
#include "EditorPick.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "HKGameShared/Physics/StaticFieldCollision.h"
#include "HKGameShared/Physics/PlayerBody.h"
#include "HKGameShared/Settings/PlayerBodySettingsSerializer.h"

// プレビューモデルの読み込み、再生更新、体寸法と補助線。

using AnimationEditorDetail::MakeWorldMatrix;
using AnimationEditorDetail::TransformBonePosition;
using AnimationEditorDetail::PRESENTATION_SCALE_MIN;
using AnimationEditorDetail::PRESENTATION_SCALE_MAX;
using AnimationEditorDetail::DEFAULT_WEAPON_MODEL_PATH;

namespace
{
    constexpr float PREVIEW_MOVE_EPSILON = 0.0001f;
    static constexpr const char* DEFAULT_PLAYER_MODEL_PATH =
        "Data/Models/Characters/akai/Akai.fbx";
    // プレビュー中のモデルがゲーム本体のプレイヤーモデルか確認する関数
    bool IsDefaultPlayerModelPath(const std::string& _modelPath)
    {
        return ResourcePaths::NormalizeKey(_modelPath)
            == ResourcePaths::NormalizeKey(DEFAULT_PLAYER_MODEL_PATH);
    }

    /**
     * @brief プレビューモデルの読み込み基準倍率を決定します。
     * @param[in] _modelPath プレビュー対象モデルの入力パスです。
     * @return モデル固有の読み込み基準倍率です。
     */
    float ResolvePreviewScaleBase(const std::string& _modelPath)
    {
        if (IsDefaultPlayerModelPath(_modelPath))
        {
            return PlayerPresentation::PLAYER_MODEL_SCALE;
        }
        return 1.0f;
    }

    /**
     * @brief クリップ候補列をUI表示用の矢印区切り文字列へ変換します。
     * @param[in] _candidates 表示するクリップ候補列です。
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

// プレビューGameObjectを検索する関数
GameObject* AnimationEditorSystem::GetPreviewObject()
{
    if (IsValidObjectId(m_previewObjectId))
    {
        return m_runtime.GetWorld().FindObject(m_previewObjectId);
    }
    return nullptr;
}

/** @brief 現在のプレビューで利用できる描画・スキン参照を取得します。 @return 未初期化の参照はnullptrのまま返します。 */
AnimationEditorSystem::PreviewContext AnimationEditorSystem::GetPreviewContext()
{
    PreviewContext context;
    context.m_object = GetPreviewObject();
    if (context.m_object != nullptr)
    {
        context.m_renderer = context.m_object->GetComponent<ModelRendererComponent>();
    }
    if (context.m_renderer != nullptr)
    {
        if (context.m_renderer->GetModel() != nullptr)
        {
            context.m_modelData = context.m_renderer->GetModel().get();
        }
        context.m_skin = context.m_renderer->Skin();
    }
    return context;
}

// 入力パスのモデルをプレビューへ読み込む関数
bool AnimationEditorSystem::LoadPreviewModel()
{
    const std::filesystem::path resolvedPath = DataPathResolver::Resolve(m_modelPath);
    std::error_code errorCode;
    const bool isRegularFile = std::filesystem::is_regular_file(resolvedPath, errorCode);
    if (!isRegularFile || errorCode)
    {
        m_statusMessage = "モデルファイルが見つかりません。";
        return false;
    }

    GameObject* object = GetPreviewObject();
    if (object == nullptr)
    {
        m_statusMessage = "プレビューオブジェクトを利用できません。";
        return false;
    }
    ModelRendererComponent* renderer = object->GetComponent<ModelRendererComponent>();
    if (renderer == nullptr)
    {
        renderer = object->AddComponent<ModelRendererComponent>();
    }
    const float previewScaleBase = ResolvePreviewScaleBase(m_modelPath);
    ModelCache::Invalidate(
        resolvedPath,
        ModelCache::LoadParams{ previewScaleBase, true, false });
    bool isPreviewLoaded = false;
    if (renderer != nullptr)
    {
        isPreviewLoaded = renderer->Load(m_modelPath, previewScaleBase, true, false, true,
            PlayerAnimationResolver::PLAYER_CLIP_NAMES);
    }
    if (!isPreviewLoaded)
    {
        m_statusMessage = "モデルの読み込みに失敗しました。";
        return false;
    }
    ModelPresentationStore presentationStore(m_presentationFilePath);
    if (const ModelPresentation* stored = presentationStore.Find(m_modelPath))
    {
        ModelPresentation presentation = *stored;
        if (IsDefaultPlayerModelPath(m_modelPath))
        {
            // ゲームと同じく、プレイヤーのY補正はCapsule寸法から導出します。
            presentation.m_positionOffset.y = PlayerPresentation::GetModelGroundOffset();
        }
        renderer->SetPresentation(presentation);
    }
    else if (IsDefaultPlayerModelPath(m_modelPath))
    {
        renderer->SetPresentation(ModelPresentation{
            Vector3{ 0.0f, PlayerPresentation::GetModelGroundOffset(), 0.0f },
            PlayerPresentation::PLAYER_MODEL_YAW_OFFSET_DEGREES,
            1.0f});
    }
    else if (renderer->IsSkinned() && renderer->GetModel()->HasBounds()
        && renderer->GetModel()->FindBoneIndex("mixamorig:Hips") >= 0)
    {
        // 未設定の共有リグは実測全高から初期表示を合わせ、単位の違いによる巨大表示を防ぎます。
        const Model& model = *renderer->GetModel();
        const float baseHeight = (model.GetBoundsMax().y - model.GetBoundsMin().y) * model.GetScaleBase();
        if (std::isfinite(baseHeight) && baseHeight > 0.0001f)
        {
            const float scale = std::clamp(PlayerBody::GetHeight() / baseHeight,
                PRESENTATION_SCALE_MIN, PRESENTATION_SCALE_MAX);
            renderer->SetPresentation(ModelPresentation{
                Vector3{ 0.0f, PlayerPresentation::GetModelGroundOffset()
                    - model.GetBoundsMin().y * model.GetScaleBase() * scale, 0.0f },
                PlayerPresentation::PLAYER_MODEL_YAW_OFFSET_DEGREES, scale });
        }
    }
    renderer->SetColor(0.8f, 0.8f, 0.8f);
    const bool isAttachmentAvailable = renderer->AddAttachment(
            "Weapon",
            DEFAULT_WEAPON_MODEL_PATH,
            "mixamorig:RightHand");
    if (isAttachmentAvailable)
    {
        renderer->SetAttachmentVisible("Weapon", true);
    }
    m_presentation = renderer->GetPresentation();
    const ModelRendererComponent::Attachment* attachment =
        renderer->FindAttachment("Weapon");
    if (attachment != nullptr)
    {
        strncpy_s(
            m_attachmentModelPath.data(),
            m_attachmentModelPath.size(),
            attachment->m_modelPath.c_str(),
            _TRUNCATE);
    }
    m_appliedClipAttachmentClip.clear();
    m_hasWeaponUndo = false;
    m_hasBoneUndo = false;
    LoadClipAttachments();
    LoadAnimationSources();
    UpdatePresentationCode();
    m_selectedClipIndex = 0;
    m_crossfadeClipIndex = 0;
    m_selectedBoneIndex = -1;
    m_selectedBoneCorrection = {};
    m_gizmoTarget = GIZMO_TARGET::WEAPON;
    // ゲームと同じくCapsule中心を原点にすることで、表示補正の意味を一致させます。
    object->GetTransform().m_position = Vector3{ 0.0f, PlayerBody::GetHalfHeight(), 0.0f };
    m_previewDriveMode = PREVIEW_DRIVE_MODE::MANUAL;
    m_previewJumpAnimation = {};
    m_previewJumpHeight = 0.0f;
    m_previewJumpVelocity = 0.0f;
    m_previousLocomotionClip = "Idle";
    renderer->SetAnimationPlaying(true);
    const bool hasNoAnimationClips = renderer->IsSkinned()
        && renderer->GetModel() != nullptr
        && renderer->GetModel()->GetClipNames().empty();
    if (hasNoAnimationClips)
    {
        const std::string stem = std::filesystem::path(m_modelPath).stem().string();
        m_statusMessage = "モデルを読み込みましたが、クリップが0本です。"
            + stem + "_Idle.fbx などを同じ場所へ置いてください。";
        if (!isAttachmentAvailable)
        {
            m_statusMessage += " AK74アタッチメントは利用できません。";
        }
    }
    else
    {
        if (isAttachmentAvailable)
        {
            m_statusMessage = "モデルを読み込みました。";
        }
        else
        {
            m_statusMessage = "モデルを読み込みましたが、AK74アタッチメントを利用できません。";
        }
    }
    if (m_clipSourcePath[0] == '\0')
    {
        strncpy_s(m_clipSourcePath.data(), m_clipSourcePath.size(), m_modelPath.c_str(), _TRUNCATE);
    }
    if (m_clipName[0] == '\0')
    {
        strncpy_s(m_clipName.data(), m_clipName.size(), "NewClip", _TRUNCATE);
    }
    return true;
}

// 移動プレビューを停止して時刻とクリップ固有倍率を戻す関数
void AnimationEditorSystem::StopPreviewPlayback(ModelRendererComponent& _renderer)
{
    m_previewDriveMode = PREVIEW_DRIVE_MODE::MANUAL;
    m_previewJumpAnimation = {};
    m_previewJumpHeight = 0.0f;
    m_previewJumpVelocity = 0.0f;
    _renderer.SetAnimationPlaying(false);
    if (SkinnedModelInstance* skin = _renderer.Skin(); skin != nullptr)
    {
        // SetTimeだけではJump用倍率が残るため、既定倍率で先頭姿勢を作り直す。
        _renderer.PlayClip(skin->GetCurrentClipName(), m_isLooping);
    }
}

// 入力状態に合わせて移動プレビューとクリップ姿勢を更新する関数
void AnimationEditorSystem::UpdatePreview()
{
    if (!m_isVisible)
    {
        return;
    }
    const PreviewContext preview = GetPreviewContext();
    ModelRendererComponent* renderer = preview.m_renderer;
    SkinnedModelInstance* skin = preview.m_skin;
    if (renderer == nullptr || !renderer->IsSkinned() || skin == nullptr)
    {
        return;
    }
    const Vector3 modelRight = Vector3::TransformNormal(
        Vector3{ 1.0f, 0.0f, 0.0f },
        DirectX::SimpleMath::Matrix::CreateRotationY(
            -renderer->GetPresentation().m_yawOffsetDegrees * DirectX::XM_PI / 180.0f));
    skin->SetUpperBodyAimPitchDegrees(m_previewAimPitchDegrees, modelRight);
    // ドラッグ中の姿勢を入力プレビューで上書きしないようにします。
    if (m_gizmo.IsDragging())
    {
        return;
    }
    m_requestedClip = skin->GetCurrentClipName();
    m_playingClip = skin->GetCurrentClipName();
    m_fallbackChainText.clear();
    m_inputSpeed = 0.0f;
    m_previewForwardSpeed = 0.0f;
    m_previewStrafeSpeed = 0.0f;
    m_previewDirection = "停止";
    m_isMoving = false;
    m_previewIsGrounded = true;
    m_previewIsCrouching = false;
    m_previewIsAiming = false;
    m_previewIsReloading = false;

    if (m_previewDriveMode == PREVIEW_DRIVE_MODE::MANUAL)
    {
        // 移動テストから手動へ戻したときは現在時刻を保ち、Jump専用倍率を解除する。
        if (m_previewJumpAnimation.m_phase != PLAYER_JUMP_ANIMATION_PHASE::NONE
            && !skin->GetCurrentClipName().empty())
        {
            renderer->PlayClip(skin->GetCurrentClipName(), m_isLooping, skin->GetTimeSeconds());
        }
        m_previewJumpAnimation = {};
        m_previewJumpHeight = 0.0f;
        m_previewJumpVelocity = 0.0f;
        skin->SetPlaybackSpeed(m_playbackSpeed);
        ApplyClipAttachmentToPreview(*renderer);
        return;
    }

    const KeyboardInput& keyboard = m_runtime.GetWindowSystem().GetKeyboard();
    const ImGuiIO& imguiIo = ImGui::GetIO();
    float moveX = 0.0f;
    float moveZ = 0.0f;
    if (!imguiIo.WantCaptureKeyboard)
    {
        moveX = keyboard.GetAxis('A', 'D');
        moveZ = keyboard.GetAxis('S', 'W');
    }
    const float moveLength = std::sqrt(moveX * moveX + moveZ * moveZ);
    if (moveLength > 1.0f)
    {
        moveX /= moveLength;
        moveZ /= moveLength;
    }

    const bool isJumpPressed = !imguiIo.WantCaptureKeyboard && keyboard.IsPressed(VK_SPACE);
    float previewDeltaTime = 0.0f;
    if (std::isfinite(imguiIo.DeltaTime))
    {
        previewDeltaTime = std::clamp(imguiIo.DeltaTime, 0.0f, 0.1f);
    }
    if (m_isGroundedOverride)
    {
        m_previewJumpHeight = 0.0f;
        m_previewJumpVelocity = 0.0f;
    }
    else if (renderer->IsAnimationPlaying())
    {
        if (isJumpPressed && m_previewJumpHeight <= 0.0f)
        {
            m_previewJumpVelocity = Simulation::PLAYER_JUMP_SPEED;
        }
        if (m_previewJumpHeight > 0.0f || m_previewJumpVelocity > 0.0f)
        {
            m_previewJumpHeight += m_previewJumpVelocity * previewDeltaTime
                + 0.5f * Simulation::GRAVITY_ACCELERATION * previewDeltaTime * previewDeltaTime;
            m_previewJumpVelocity += Simulation::GRAVITY_ACCELERATION * previewDeltaTime;
            if (m_previewJumpHeight <= 0.0f)
            {
                m_previewJumpHeight = 0.0f;
                m_previewJumpVelocity = 0.0f;
            }
        }
    }
    const bool isCrouchKeyHeld = !imguiIo.WantCaptureKeyboard
        && (keyboard.IsDown('C') || keyboard.IsPressed('C')
            || keyboard.IsDown(VK_CONTROL) || keyboard.IsPressed(VK_CONTROL));
    const bool isReloadKeyHeld = !imguiIo.WantCaptureKeyboard
        && (keyboard.IsDown('R') || keyboard.IsPressed('R'));
    const bool isAimKeyHeld = !imguiIo.WantCaptureMouse
        && (keyboard.IsDown(VK_RBUTTON) || keyboard.IsPressed(VK_RBUTTON));
    m_isMoving = moveLength > PREVIEW_MOVE_EPSILON;
    m_inputSpeed = 0.0f;
    if (m_isMoving)
    {
        m_inputSpeed = m_moveSpeed;
    }
    if (m_isFacingMoveDirection && m_isMoving)
    {
        m_previewForwardSpeed = m_inputSpeed;
    }
    else
    {
        m_previewForwardSpeed = moveZ * m_inputSpeed;
        m_previewStrafeSpeed = moveX * m_inputSpeed;
    }
    m_previewIsGrounded = m_previewJumpHeight <= 0.0f && m_previewJumpVelocity <= 0.0f;
    m_previewIsCrouching = m_isCrouching || isCrouchKeyHeld;
    m_previewIsAiming = m_isAiming || isAimKeyHeld;
    m_previewIsReloading = m_isReloading || isReloadKeyHeld;

    if (m_isFacingMoveDirection && m_isMoving)
    {
        preview.m_object->GetTransform().m_rotation = Quaternion::CreateFromYawPitchRoll(
            std::atan2(moveX, moveZ), 0.0f, 0.0f);
    }

    const PLAYER_JUMP_ANIMATION_PHASE previousJumpPhase = m_previewJumpAnimation.m_phase;
    const bool isPhaseClipFinished = skin->IsFinished()
        && ((previousJumpPhase == PLAYER_JUMP_ANIMATION_PHASE::JUMP && skin->GetCurrentClipName() == "Jump")
            || (previousJumpPhase == PLAYER_JUMP_ANIMATION_PHASE::LAND && skin->GetCurrentClipName() == "Land"));
    if (renderer->IsAnimationPlaying())
    {
        PlayerAnimationResolver::AdvanceJumpAnimation(m_previewJumpAnimation,
            previewDeltaTime, true, true, m_previewIsGrounded, m_previewJumpVelocity,
            isPhaseClipFinished, renderer->GetModel()->FindClip("Land") != nullptr);
    }
    PlayerAnimInput input;
    input.m_isMotionInitialized = true;
    input.m_horizontalSpeed = m_inputSpeed;
    input.m_isGrounded = m_previewIsGrounded;
    input.m_verticalVelocity = m_previewJumpVelocity;
    input.m_jumpPhase = m_previewJumpAnimation.m_phase;
    input.m_lifeState = PLAYER_LIFE_STATE::ALIVE;
    input.m_isReloading = m_previewIsReloading;
    input.m_previousClip = m_previousLocomotionClip;
    input.m_isAiming = m_previewIsAiming;
    input.m_isCrouching = m_previewIsCrouching;
    input.m_forwardSpeed = m_previewForwardSpeed;
    input.m_strafeSpeed = m_previewStrafeSpeed;
    const PlayerAnimOutput output = PlayerAnimationResolver::Resolve(input);
    m_requestedClip = output.m_clip;
    m_previousLocomotionClip = output.m_clip;

    const PlayerAnimationResolver::LOCOMOTION_DIRECTION direction =
        PlayerAnimationResolver::ResolveLocomotionDirection(
            input.m_forwardSpeed, input.m_strafeSpeed, input.m_previousClip);
    if (!m_isMoving)
    {
        m_previewDirection = "停止";
    }
    else if (direction == PlayerAnimationResolver::LOCOMOTION_DIRECTION::FORWARD)
    {
        m_previewDirection = "前";
    }
    else if (direction == PlayerAnimationResolver::LOCOMOTION_DIRECTION::BACKWARD)
    {
        m_previewDirection = "後";
    }
    else if (direction == PlayerAnimationResolver::LOCOMOTION_DIRECTION::LEFT)
    {
        m_previewDirection = "左";
    }
    else
    {
        m_previewDirection = "右";
    }

    const std::vector<std::string_view> fallbackChain =
        PlayerAnimationResolver::BuildFallbackChain(output.m_clip);
    std::vector<std::string_view> attemptedFallbackChain;
    std::string resolvedClip;
    for (const std::string_view candidate : fallbackChain)
    {
        attemptedFallbackChain.push_back(candidate);
        if (renderer->GetModel()->FindClip(std::string(candidate)) != nullptr)
        {
            resolvedClip = candidate;
            break;
        }
    }
    if (!resolvedClip.empty())
    {
        m_playingClip = resolvedClip;
        if (resolvedClip != output.m_clip)
        {
            m_fallbackChainText = FormatAnimationClipChain(attemptedFallbackChain);
        }
        const bool isNewOneShot = previousJumpPhase != m_previewJumpAnimation.m_phase
            && (m_previewJumpAnimation.m_phase == PLAYER_JUMP_ANIMATION_PHASE::JUMP
                || m_previewJumpAnimation.m_phase == PLAYER_JUMP_ANIMATION_PHASE::LAND);
        const PlayerAnimPlayback playback = PlayerAnimationResolver::ResolvePlayback(
            output.m_clip, resolvedClip, renderer->GetModel()->FindClip(resolvedClip)->m_durationSeconds);
        if (isNewOneShot && resolvedClip == output.m_clip && resolvedClip == skin->GetCurrentClipName())
        {
            renderer->PlayClip(resolvedClip, false, playback.m_startTimeSeconds, playback.m_clipSpeed);
        }
        else if (resolvedClip != skin->GetCurrentClipName())
        {
            bool shouldLoop = true;
            if (resolvedClip == output.m_clip)
            {
                shouldLoop = output.m_loop;
            }
            renderer->CrossFadeTo(resolvedClip, shouldLoop,
                playback.m_blendSeconds, playback.m_startTimeSeconds, playback.m_clipSpeed);
        }
    }
    skin->SetPlaybackSpeed(m_playbackSpeed);
    ApplyClipAttachmentToPreview(*renderer);
}

// モデルの実測全高を表示倍率込みで求める関数
float AnimationEditorSystem::MeasureModelHeight(const Model& _model) const
{
    if (!_model.HasBounds())
    {
        return 0.0f;
    }

    const float rawHeight = _model.GetBoundsMax().y - _model.GetBoundsMin().y;
    float scaleBase = 1.0f;
    if (_model.GetScaleBase() > 0.0f)
    {
        scaleBase = _model.GetScaleBase();
    }
    float uniformScale = 1.0f;
    if (m_presentation.m_uniformScale > 0.0f)
    {
        uniformScale = m_presentation.m_uniformScale;
    }
    return rawHeight * scaleBase * uniformScale;
}

// 現在のCapsule寸法をプレビュー位置と接地オフセットへ反映する関数
void AnimationEditorSystem::ApplyPlayerBodyToPreview(ModelRendererComponent& _renderer)
{
    GameObject* object = GetPreviewObject();
    if (object != nullptr)
    {
        // ゲームと同じくCapsule中心を原点として扱います。
        object->GetTransform().m_position = Vector3{ 0.0f, PlayerBody::GetHalfHeight(), 0.0f };
    }
    m_presentation.m_positionOffset.y = PlayerPresentation::GetModelGroundOffset();
    _renderer.SetPresentation(m_presentation);
    UpdatePresentationCode();
}

// 当たり判定Capsuleの調整UIを描画する関数
void AnimationEditorSystem::DrawPlayerBodyPanel(ModelRendererComponent& _renderer, const Model* _model)
{
    ImGui::SeparatorText("当たり判定");
    ImGui::PushID("PlayerBodyPanel");

    PlayerBodyDimensions dimensions = PlayerBody::Get();
    float height = dimensions.m_halfHeight * 2.0f;
    bool isChanged = false;
    if (ImGui::DragFloat(
        "半径##PlayerBodyRadius",
        &dimensions.m_radius,
        0.005f,
        PlayerBody::MIN_RADIUS,
        PlayerBody::MAX_RADIUS,
        "%.3f"))
    {
        isChanged = true;
    }
    if (ImGui::DragFloat(
        "全高##PlayerBodyHeight",
        &height,
        0.01f,
        PlayerBody::MIN_HALF_HEIGHT * 2.0f,
        PlayerBody::MAX_HALF_HEIGHT * 2.0f,
        "%.3f"))
    {
        isChanged = true;
    }
    if (isChanged)
    {
        dimensions.m_halfHeight = height * 0.5f;
        if (PlayerBody::Set(dimensions))
        {
            ApplyPlayerBodyToPreview(_renderer);
            m_playerBodyStatus.clear();
        }
        else
        {
            m_playerBodyStatus = "半径より低いCapsuleは設定できません。";
        }
    }

    float measuredHeight = 0.0f;
    if (_model != nullptr)
    {
        measuredHeight = MeasureModelHeight(*_model);
    }
    if (measuredHeight > 0.0f)
    {
        ImGui::Text("モデル実測全高: %.3f m", measuredHeight);
        if (ImGui::Button("モデルの高さに合わせる##FitPlayerBodyToModel"))
        {
            PlayerBodyDimensions fitted = PlayerBody::Get();
            fitted.m_halfHeight = measuredHeight * 0.5f;
            if (PlayerBody::Set(fitted))
            {
                ApplyPlayerBodyToPreview(_renderer);
                m_playerBodyStatus = "モデルの高さへ合わせました。";
            }
            else
            {
                m_playerBodyStatus = "この高さは設定できる範囲外です。";
            }
        }
        if (ImGui::Button("モデルを当たり判定に合わせる##FitModelToPlayerBody"))
        {
            float currentScale = 1.0f;
            if (m_presentation.m_uniformScale > 0.0f)
            {
                currentScale = m_presentation.m_uniformScale;
            }
            // 実測値は現在の表示倍率込みなので、一度割ってから目標倍率を求めます。
            const float baseHeight = measuredHeight / currentScale;
            if (baseHeight > 0.0f)
            {
                m_presentation.m_uniformScale = (std::clamp)(
                    PlayerBody::GetHeight() / baseHeight,
                    PRESENTATION_SCALE_MIN,
                    PRESENTATION_SCALE_MAX);
                ApplyPlayerBodyToPreview(_renderer);
                m_playerBodyStatus = "当たり判定の高さへモデルを合わせました。";
            }
        }
    }
    else
    {
        ImGui::TextDisabled("モデル未読み込みのため実測値がありません。");
    }

    if (ImGui::Button("設定を保存##SavePlayerBody"))
    {
        if (PlayerBodySettingsSerializer::Save(
            PlayerBodySettingsSerializer::DEFAULT_FILE_PATH,
            PlayerBody::Get()))
        {
            m_playerBodyStatus = "当たり判定を保存しました。";
        }
        else
        {
            m_playerBodyStatus = "当たり判定の保存に失敗しました。";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("既定へ戻す##ResetPlayerBody"))
    {
        PlayerBody::Reset();
        ApplyPlayerBodyToPreview(_renderer);
        m_playerBodyStatus = "既定値へ戻しました。保存するまでファイルは変わりません。";
    }
    if (!m_playerBodyStatus.empty())
    {
        ImGui::TextWrapped("%s", m_playerBodyStatus.c_str());
    }
    ImGui::TextDisabled("サーバーとクライアントは同じ設定ファイルを読み込みます。");
    ImGui::PopID();
}

// 当たり判定Capsuleをワイヤーフレームで描画する関数
void AnimationEditorSystem::DrawPlayerBodyWire() const
{
    constexpr int SEGMENTS = 24;
    constexpr float PI = 3.14159265358979323846f;
    const DirectX::XMFLOAT4 color{ 0.2f, 0.9f, 0.9f, 1.0f };
    const float radius = PlayerBody::GetRadius();
    const float halfHeight = PlayerBody::GetHalfHeight();
    // Capsuleの直線部分の端（球中心）の高さです。
    const float segmentTop = halfHeight * 2.0f - radius;
    const float segmentBottom = radius;

    const auto addRing = [&](float _centerY)
    {
        for (int index = 0; index < SEGMENTS; ++index)
        {
            const float angleA = 2.0f * PI * static_cast<float>(index) / SEGMENTS;
            const float angleB = 2.0f * PI * static_cast<float>(index + 1) / SEGMENTS;
            Geometory::AddLine(
                { std::cos(angleA) * radius, _centerY, std::sin(angleA) * radius }, color,
                { std::cos(angleB) * radius, _centerY, std::sin(angleB) * radius }, color);
        }
    };

    const auto addArc = [&](float _centerY, float _directionY, float _axisX, float _axisZ)
    {
        for (int index = 0; index < SEGMENTS / 2; ++index)
        {
            const float angleA = PI * static_cast<float>(index) / (SEGMENTS / 2);
            const float angleB = PI * static_cast<float>(index + 1) / (SEGMENTS / 2);
            const float sinA = std::sin(angleA);
            const float sinB = std::sin(angleB);
            Geometory::AddLine(
                { _axisX * sinA * radius,
                  _centerY + _directionY * std::cos(angleA) * radius,
                  _axisZ * sinA * radius },
                color,
                { _axisX * sinB * radius,
                  _centerY + _directionY * std::cos(angleB) * radius,
                  _axisZ * sinB * radius },
                color);
        }
    };

    addRing(segmentBottom);
    addRing(segmentTop);
    addRing(halfHeight);
    addArc(segmentTop, 1.0f, 1.0f, 0.0f);
    addArc(segmentTop, 1.0f, 0.0f, 1.0f);
    addArc(segmentBottom, -1.0f, 1.0f, 0.0f);
    addArc(segmentBottom, -1.0f, 0.0f, 1.0f);
    for (int index = 0; index < 4; ++index)
    {
        const float angle = 2.0f * PI * static_cast<float>(index) / 4.0f;
        const float x = std::cos(angle) * radius;
        const float z = std::sin(angle) * radius;
        Geometory::AddLine({ x, segmentBottom, z }, color, { x, segmentTop, z }, color);
    }
    Geometory::DrawLines();
}

// 地面、身長リファレンス、スケルトン線を描画する関数
void AnimationEditorSystem::DrawPreviewHelpers() const
{
    if (!m_isVisible)
    {
        return;
    }

    if (m_showPlayerBody)
    {
        DrawPlayerBodyWire();
    }

    if (m_showGroundGrid)
    {
        Geometory::AddLine({ -0.4f, 0.0f, 0.0f }, { 0.8f, 0.8f, 0.2f, 1.0f },
            { 0.4f, 0.0f, 0.0f }, { 0.8f, 0.8f, 0.2f, 1.0f });
        Geometory::AddLine({ 0.0f, 0.0f, -0.4f }, { 0.8f, 0.8f, 0.2f, 1.0f },
            { 0.0f, 0.0f, 0.4f }, { 0.8f, 0.8f, 0.2f, 1.0f });
        Geometory::AddLine({ 0.0f, 0.0f, 0.0f }, { 0.8f, 0.8f, 0.2f, 1.0f },
            { 0.0f, PlayerBody::GetHalfHeight() * 2.0f, 0.0f }, { 0.8f, 0.8f, 0.2f, 1.0f });
    }

    GameObject* object = const_cast<AnimationEditorSystem*>(this)->GetPreviewObject();
    const ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    const Model* model = nullptr;
    const SkinnedModelInstance* skin = nullptr;
    if (renderer != nullptr)
    {
        if (renderer->GetModel() != nullptr)
        {
            model = renderer->GetModel().get();
        }
        skin = renderer->Skin();
    }
    if (!m_showSkeleton || model == nullptr || skin == nullptr)
    {
        if (m_showGroundGrid)
        {
            Geometory::DrawLines();
        }
        return;
    }

    const Transform& transform = object->GetTransform();
    const DirectX::XMMATRIX modelMatrix =
        ModelPresentationMath::MakeMatrix(renderer->GetPresentation(), model->GetScaleBase())
        * MakeWorldMatrix(transform);
    const auto& poses = skin->GetGlobalPose();
    const auto& skeleton = model->GetSkeleton();
    const DirectX::XMFLOAT4 boneColor{ 0.2f, 1.0f, 0.4f, 1.0f };
    const ModelRendererComponent::Attachment* attachment =
        renderer->FindAttachment("Weapon");
    int selectedSocketBoneIndex = -1;
    if (attachment != nullptr)
    {
        selectedSocketBoneIndex = attachment->m_socketBoneIndex;
    }
    const DirectX::XMFLOAT4 socketBoneColor{ 1.0f, 0.25f, 0.1f, 1.0f };
    for (std::size_t index = 0; index < skeleton.size() && index < poses.size(); ++index)
    {
        const int parentIndex = skeleton[index].m_parentIndex;
        if (parentIndex < 0 || static_cast<std::size_t>(parentIndex) >= poses.size())
        {
            continue;
        }
        const DirectX::XMFLOAT3 start = TransformBonePosition(poses[index], modelMatrix);
        const DirectX::XMFLOAT3 end = TransformBonePosition(poses[static_cast<std::size_t>(parentIndex)], modelMatrix);
        const bool isSocketEdge = static_cast<int>(index) == selectedSocketBoneIndex
            || parentIndex == selectedSocketBoneIndex;
        if (isSocketEdge)
        {
            Geometory::AddLine(start, socketBoneColor, end, socketBoneColor);
        }
        else
        {
            Geometory::AddLine(start, boneColor, end, boneColor);
        }
    }
    Geometory::DrawLines();

    SceneCamera& camera = const_cast<AnimationEditorSystem*>(this)
        ->m_runtime.GetRenderSystem().GetCamera();
    const DirectX::XMFLOAT4X4 view = camera.GetView(false);
    const DirectX::XMFLOAT4X4 projection = camera.GetProj(false);
    const ImVec2 screenSize(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    const ImVec2 viewportPosition = ImGui::GetMainViewport()->Pos;
    ImDrawList* drawList = ImGui::GetForegroundDrawList();
    if (drawList == nullptr)
    {
        return;
    }
    constexpr ImU32 BONE_POINT_COLOR = IM_COL32(70, 170, 255, 220);
    constexpr ImU32 SELECTED_BONE_POINT_COLOR = IM_COL32(255, 220, 50, 255);
    for (std::size_t index = 0; index < skeleton.size() && index < poses.size(); ++index)
    {
        if (!skeleton[index].m_hasVertexWeight)
        {
            continue;
        }
        const DirectX::XMFLOAT3 worldPosition = TransformBonePosition(
            poses[index], modelMatrix);
        const Vector3 worldPoint{
            worldPosition.x, worldPosition.y, worldPosition.z};
        ImVec2 screenPoint;
        if (!ProjectWorldToScreen(
            view,
            projection,
            worldPoint,
            screenSize,
            screenPoint))
        {
            continue;
        }
        screenPoint.x += viewportPosition.x;
        screenPoint.y += viewportPosition.y;
        const bool isSelected = static_cast<int>(index) == m_selectedBoneIndex;
        if (isSelected)
        {
            drawList->AddCircleFilled(screenPoint, 8.0f, SELECTED_BONE_POINT_COLOR);
        }
        else
        {
            drawList->AddCircleFilled(screenPoint, 5.0f, BONE_POINT_COLOR);
        }
    }
}
