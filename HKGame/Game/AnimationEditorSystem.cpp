#include "AnimationEditorSystem.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <utility>
#include <vector>

#include "AnimationEditorSystemInternal.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "13-Render/Core/Model.h"
#include "13-Render/Core/SkinnedModelInstance.h"
#include "99-ThirdParty/Include/imgui/imgui.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/ResourcePaths.h"
#include "13-Render/Camera/SceneCamera.h"
#include "13-Render/RenderSystem.h"

// 初期化、モデル選択とエディターパネルの配置。

using AnimationEditorDetail::PRESENTATION_SCALE_MIN;
using AnimationEditorDetail::PRESENTATION_SCALE_MAX;
using AnimationEditorDetail::PRESENTATION_SCALE_DRAG_SPEED;
using AnimationEditorDetail::POSITION_OFFSET_DRAG_SPEED;

namespace
{
    constexpr float EDITOR_LAYOUT_BASE_FONT_SIZE = 18.0f;
    constexpr ImGuiWindowFlags FIXED_PANEL_FLAGS =
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoSavedSettings;
    /**
     * @brief 固定パネルの位置、サイズ、所属ビューポートを次のBeginへ適用します。
     * @param[in] _viewport 固定パネルを表示するメインビューポートです。
     * @param[in] _rect 適用する固定パネル矩形です。
     */
    void ApplyFixedPanelLayout(const ImGuiViewport& _viewport, const AnimationEditorPanelRect& _rect)
    {
        ImGui::SetNextWindowViewport(_viewport.ID);
        ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(_rect.m_x, _rect.m_y), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(_rect.m_width, _rect.m_height), ImGuiCond_Always);
        ImGui::SetNextWindowCollapsed(false, ImGuiCond_Always);
    }

    /**
     * @brief 現在のImGuiスタイルから固定パネルに必要な最小外形寸法を求めます。
     * @param[out] _outWidth 固定パネルに必要な最小幅です。
     * @param[out] _outHeight 固定パネルに必要な最小高さです。
     */
    void GetFixedPanelMinimumSize(float& _outWidth, float& _outHeight)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float fontSize = ImGui::GetFontSize();
        _outWidth = (std::max)(style.WindowMinSize.x,
            fontSize + style.WindowPadding.x * 2.0f);
        _outHeight = (std::max)(style.WindowMinSize.y,
            fontSize * 2.0f + style.FramePadding.y * 2.0f + style.WindowPadding.y * 2.0f);
    }
}

// アニメーションエディターを生成する関数
AnimationEditorSystem::AnimationEditorSystem(ClientRuntime& _runtime, std::string _modelPath)
    : m_runtime(_runtime)
    , m_modelPath(std::move(_modelPath))
{
    strncpy_s(m_modelPathInput.data(), m_modelPathInput.size(), m_modelPath.c_str(), _TRUNCATE);
}

// プレビュー用GameObjectを生成してモデルを読み込む関数
bool AnimationEditorSystem::Initialize()
{
    // 初期化が失敗したフレームでRenderGuiへ進まないよう、成功時まで非表示を保ちます。
    m_isVisible = false;
    if (GetPreviewObject() == nullptr)
    {
        GameObject* object = m_runtime.GetWorld().CreateObject();
        if (object == nullptr)
        {
            m_statusMessage = "プレビューオブジェクトの生成に失敗しました。";
            return false;
        }
        object->SetName("AnimationPreview");
        object->SetUpdateEnabled(false);
        object->SetFixedUpdateEnabled(false);
        m_previewObjectId = object->GetId();
    }

    m_runtime.GetRenderSystem().GetCamera().SetViewMode(CAMERA_VIEW_MODE::THIRD_PERSON);
    m_runtime.GetRenderSystem().GetCamera().SetTarget({ 0.0f, 1.0f, 0.0f });
    RefreshAttachmentModelCandidates();
    const bool isLoaded = LoadPreviewModel();
    if (!isLoaded)
    {
        // 再試行前に失敗したプレビューObjectと入力状態を残さない。
        Shutdown();
        m_isVisible = false;
        return false;
    }

    m_isVisible = true;
    m_runtime.SetWorldGridVisible(m_showGroundGrid);
    bool isHistorySaved = true;
    if (m_modelHistory.Add(m_modelPath))
    {
        isHistorySaved = m_modelHistory.Save();
    }
    if (!isHistorySaved)
    {
        m_modelHistoryStatus = "モデル履歴を保存できませんでした。";
    }
    return true;
}

/** @brief 指定モデルへの切り替えを未保存確認後に予約します。 @param[in] _modelPath 切り替え先のモデルパスです。 */
void AnimationEditorSystem::RequestModelSwitch(const std::string& _modelPath)
{
    if (_modelPath.empty())
    {
        m_statusMessage = "モデルパスを入力してください。";
        return;
    }
    m_pendingModelSwitchPath = _modelPath;
    m_hasPendingModelSwitch = true;
}

/** @brief 予約済みモデルの切り替えを保存または破棄後に確定します。 @param[in] _isSavingChanges 保存してから切り替える場合はtrueです。 @return 切り替えに成功した場合はtrueです。 */
bool AnimationEditorSystem::ConfirmModelSwitch(bool _isSavingChanges)
{
    if (!m_hasPendingModelSwitch)
    {
        return false;
    }
    if (_isSavingChanges)
    {
        GameObject* object = GetPreviewObject();
        ModelRendererComponent* renderer = nullptr;
        if (object != nullptr)
        {
            renderer = object->GetComponent<ModelRendererComponent>();
        }
        if (renderer == nullptr)
        {
            m_statusMessage = "プレビュー中のモデルを利用できません。";
            return false;
        }
        SaveAll(*renderer);
        if (HasUnsavedChanges())
        {
            m_statusMessage = "未保存の変更を保存できないため、モデルを切り替えませんでした。";
            return false;
        }
    }
    if (!SwitchModel(m_pendingModelSwitchPath))
    {
        return false;
    }
    CancelModelSwitch();
    return true;
}

/** @brief 予約済みモデルの切り替えを取り消します。 */
void AnimationEditorSystem::CancelModelSwitch()
{
    m_pendingModelSwitchPath.clear();
    m_hasPendingModelSwitch = false;
}

/** @brief 予約済みモデルへの切り替え確認モーダルを描画します。 */
void AnimationEditorSystem::DrawModelSwitchModal()
{
    if (!ImGui::BeginPopupModal("モデル切り替えの確認##ModelSwitchConfirm", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    ImGui::TextUnformatted("未保存の変更があります。保存してからモデルを切り替えますか？");
    if (ImGui::Button("保存して切り替え##SaveAndSwitch"))
    {
        if (ConfirmModelSwitch(true))
        {
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("破棄して切り替え##DiscardAndSwitch"))
    {
        if (ConfirmModelSwitch(false))
        {
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("キャンセル##CancelModelSwitch"))
    {
        CancelModelSwitch();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

/** @brief 指定モデルをプレビューへ切り替え、履歴とゲーム用モデル設定を保存します。 @param[in] _modelPath 切り替え先のモデルパスです。 @return 切り替えに成功した場合はtrueです。 */
bool AnimationEditorSystem::SwitchModel(const std::string& _modelPath)
{
    const std::filesystem::path resolvedPath = DataPathResolver::Resolve(_modelPath);
    std::error_code errorCode;
    const bool isRegularFile = std::filesystem::is_regular_file(resolvedPath, errorCode);
    if (!isRegularFile || errorCode)
    {
        m_statusMessage = "モデルファイルが見つかりません。";
        return false;
    }

    std::string canonicalModelPath = _modelPath;
    for (const EditorModelEntry& entry : m_modelHistory.GetEntries())
    {
        if (ResourcePaths::NormalizeKey(entry.m_modelPath) == ResourcePaths::NormalizeKey(_modelPath))
        {
            canonicalModelPath = entry.m_modelPath;
            break;
        }
    }
    const std::string previousModelPath = m_modelPath;
    m_modelPath = canonicalModelPath;
    if (!LoadPreviewModel())
    {
        m_modelPath = previousModelPath;
        return false;
    }

    strncpy_s(m_modelPathInput.data(), m_modelPathInput.size(), m_modelPath.c_str(), _TRUNCATE);
    (void)SaveCurrentModelSelection();
    return true;
}

/** @brief 現在のモデルを履歴へ登録し、ゲーム用モデル設定を保存します。 @return 履歴またはゲーム用モデル設定を保存できなかった場合はfalseです。 */
bool AnimationEditorSystem::SaveCurrentModelSelection()
{
    (void)m_modelHistory.Add(m_modelPath);
    m_modelHistory.SetGameModelPath(m_modelPath);
    if (!m_modelHistory.Save())
    {
        m_modelHistoryStatus = "モデル履歴またはゲーム用モデル設定を保存できませんでした。";
        return false;
    }
    m_modelHistoryStatus.clear();
    return true;
}

/** @brief 保存済みモデルの選択、削除、パス入力を描画します。 */
void AnimationEditorSystem::DrawModelSelector()
{
    const auto& entries = m_modelHistory.GetEntries();
    const std::vector<std::string> displayNames = BuildModelDisplayNames(entries);
    std::string previewName = std::filesystem::path(m_modelPath).stem().string();
    for (std::size_t index = 0; index < entries.size(); ++index)
    {
        if (ResourcePaths::NormalizeKey(entries[index].m_modelPath) == ResourcePaths::NormalizeKey(m_modelPath))
        {
            previewName = displayNames[index];
            break;
        }
    }
    if (ImGui::BeginCombo("モデル##ModelHistory", previewName.c_str()))
    {
        for (std::size_t index = 0; index < entries.size(); ++index)
        {
            const bool isCurrent = ResourcePaths::NormalizeKey(entries[index].m_modelPath)
                == ResourcePaths::NormalizeKey(m_modelPath);
            const std::string selectableId = displayNames[index]
                + "##ModelHistoryEntry_" + std::to_string(index);
            const float removeWidth = ImGui::CalcTextSize("×").x + ImGui::GetStyle().FramePadding.x * 2.0f;
            const float selectableWidth = (std::max)(1.0f,
                ImGui::GetContentRegionAvail().x - removeWidth - ImGui::GetStyle().ItemSpacing.x);
            const bool isSelected = ImGui::Selectable(selectableId.c_str(), isCurrent, ImGuiSelectableFlags_None,
                ImVec2(selectableWidth, 0.0f));
            if (isSelected && !isCurrent)
            {
                RequestModelSwitch(entries[index].m_modelPath);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", entries[index].m_modelPath.c_str());
            }
            ImGui::SameLine();
            const std::string removeId = "×##RemoveModel_" + std::to_string(index);
            ImGui::BeginDisabled(isCurrent);
            if (ImGui::SmallButton(removeId.c_str()))
            {
                if (m_modelHistory.Remove(entries[index].m_modelPath))
                {
                    if (!m_modelHistory.Save())
                    {
                        m_modelHistoryStatus = "モデル履歴を保存できませんでした。";
                    }
                    ImGui::EndDisabled();
                    break;
                }
            }
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    ImGui::InputText("モデルパス##ModelPath", m_modelPathInput.data(), m_modelPathInput.size());
    if (ImGui::Button("読み込み##LoadModel"))
    {
        RequestModelSwitch(m_modelPathInput.data());
    }
    const bool isConfirmationOpen = ImGui::IsPopupOpen("モデル切り替えの確認##ModelSwitchConfirm");
    if (m_hasPendingModelSwitch && !isConfirmationOpen && HasUnsavedChanges())
    {
        ImGui::OpenPopup("モデル切り替えの確認##ModelSwitchConfirm");
    }
    else if (m_hasPendingModelSwitch && !isConfirmationOpen)
    {
        if (!ConfirmModelSwitch(false))
        {
            CancelModelSwitch();
        }
    }
    if (!m_statusMessage.empty())
    {
        ImGui::TextWrapped("%s", m_statusMessage.c_str());
    }
    if (!m_modelHistoryStatus.empty())
    {
        ImGui::TextWrapped("%s", m_modelHistoryStatus.c_str());
    }
}

// アニメーションエディターのUIとプレビュー補助線を描画する関数
void AnimationEditorSystem::RenderGui()
{
    if (!m_isVisible)
    {
        return;
    }

    m_runtime.SetWorldGridVisible(m_showGroundGrid);

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    float minimumPanelWidth = 0.0f;
    float minimumPanelHeight = 0.0f;
    GetFixedPanelMinimumSize(minimumPanelWidth, minimumPanelHeight);
    m_fixedLayout = ComputeAnimationEditorFixedLayout(AnimationEditorLayoutInput{
        viewport->WorkPos.x,
        viewport->WorkPos.y,
        viewport->WorkSize.x,
        viewport->WorkSize.y,
        m_mainMenuBottom,
        ImGui::GetFontSize() / EDITOR_LAYOUT_BASE_FONT_SIZE,
        minimumPanelWidth,
        minimumPanelHeight
    });
    if (!m_fixedLayout.m_isValid)
    {
        UpdatePreview();
        UpdateViewportManipulation();
        DrawPreviewHelpers();
        return;
    }

    ApplyFixedPanelLayout(*viewport, m_fixedLayout.m_rightPanel);
    // 未保存判定は全設定を文字列化するため、このフレームの表示では一度だけ求めます。
    const bool hasUnsavedChanges = HasUnsavedChanges();
    const char* panelTitle = "アニメーションエディタ###AnimationEditor";
    if (hasUnsavedChanges)
    {
        panelTitle = "アニメーションエディタ *###AnimationEditor";
    }
    ImGui::Begin(panelTitle, nullptr, FIXED_PANEL_FLAGS);
    DrawModelSelector();
    DrawModelSwitchModal();

    const PreviewContext preview = GetPreviewContext();
    ModelRendererComponent* renderer = preview.m_renderer;
    Model* model = preview.m_modelData;
    SkinnedModelInstance* skin = preview.m_skin;

    if (hasUnsavedChanges)
    {
        ImGui::TextUnformatted("* 未保存の変更があります");
    }
    bool isSaveRequested = false;
    if (renderer)
    {
        isSaveRequested = ImGui::Button("すべて保存##SaveAll");
    }
    if (isSaveRequested)
    {
        SaveAll(*renderer);
        if (!HasUnsavedChanges())
        {
            (void)SaveCurrentModelSelection();
        }
    }
    ImGui::TextWrapped("%s", m_presentationStatus.c_str());
    ImGui::TextWrapped("%s", m_poseStatus.c_str());
    ImGui::TextWrapped("%s", m_clipStatus.c_str());
    ImGui::TextWrapped("%s", m_sourceStatus.c_str());
    if (skin != nullptr && model != nullptr)
    {
        DrawPlaybackPanel(*renderer, *model, *skin);
        DrawPreviewInputPanel(*renderer, *skin);
        DrawPresentationPanel(*renderer);
    }

    if (renderer != nullptr)
    {
        DrawPlayerBodyPanel(*renderer, model);
    }

    if (renderer != nullptr && model != nullptr)
    {
        DrawAttachmentPanel(*renderer, *model);
        DrawBoneCorrectionPanel(*renderer, *model);
    }

    ImGui::SeparatorText("表示");
    if (ImGui::Checkbox("地面グリッド##GroundGrid", &m_showGroundGrid))
    {
        m_runtime.SetWorldGridVisible(m_showGroundGrid);
    }
    ImGui::Checkbox("スケルトン線##SkeletonLines", &m_showSkeleton);
    ImGui::Checkbox("当たり判定##PlayerBodyWire", &m_showPlayerBody);
    ImGui::End();

    RenderAnimationList();
    UpdateViewportManipulation();
    DrawPreviewHelpers();
}

/** @brief 手動再生、停止、スクラブ、クロスフェードの操作を描画します。 @param[in,out] _renderer 操作対象のモデル描画Componentです。 @param[in] _model クリップを保持するモデルです。 @param[in,out] _skin 再生状態を保持するスキンです。 */
void AnimationEditorSystem::DrawPlaybackPanel(
    ModelRendererComponent& _renderer,
    Model& _model,
    SkinnedModelInstance& _skin)
{
    ImGui::SeparatorText("再生・ブレンド");
    DrawClipCombo("クリップ", "ClipSelection", m_selectedClipIndex);
    if (ImGui::Button("再生##Play"))
    {
        const auto& names = _model.GetClipNames();
        if (m_selectedClipIndex >= 0 && static_cast<std::size_t>(m_selectedClipIndex) < names.size())
        {
            m_previewDriveMode = PREVIEW_DRIVE_MODE::MANUAL;
            m_previewJumpAnimation = {};
            m_previewJumpHeight = 0.0f;
            m_previewJumpVelocity = 0.0f;
            _renderer.SetAnimationPlaying(true);
            _renderer.PlayClip(names[static_cast<std::size_t>(m_selectedClipIndex)], m_isLooping);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("停止##Stop"))
    {
        StopPreviewPlayback(_renderer);
    }
    ImGui::Checkbox("ループ##Loop", &m_isLooping);
    if (ImGui::SliderFloat("速度##Speed", &m_playbackSpeed, 0.0f, 3.0f, "%.2fx"))
    {
        _skin.SetPlaybackSpeed(m_playbackSpeed);
    }
    m_playbackSpeed = _skin.GetPlaybackSpeed();
    const float duration = static_cast<float>(_skin.GetDurationSeconds());
    m_scrubTime = static_cast<float>(_skin.GetTimeSeconds());
    const bool isTimeChanged =
        ImGui::SliderFloat("時間##Time", &m_scrubTime, 0.0f, (std::max)(duration, 0.001f));
    if (isTimeChanged)
    {
        _skin.SetTime(m_scrubTime);
    }
    if (ImGui::IsItemActive())
    {
        if (!m_isScrubbing)
        {
            m_isScrubbing = true;
            m_wasPlayingBeforeScrub = _renderer.IsAnimationPlaying();
        }
        _renderer.SetAnimationPlaying(false);
    }
    else if (m_isScrubbing)
    {
        m_isScrubbing = false;
        _renderer.SetAnimationPlaying(m_wasPlayingBeforeScrub);
    }
    DrawClipCombo("クロスフェード先", "CrossfadeTo", m_crossfadeClipIndex);
    ImGui::SliderFloat("フェード秒数##FadeSeconds", &m_crossfadeSeconds, 0.0f, 1.0f, "%.2f");
    if (ImGui::Button("ブレンド##Blend"))
    {
        const auto& names = _model.GetClipNames();
        if (m_crossfadeClipIndex >= 0 && static_cast<std::size_t>(m_crossfadeClipIndex) < names.size())
        {
            if (m_previewJumpAnimation.m_phase == PLAYER_JUMP_ANIMATION_PHASE::JUMP
                && names[static_cast<std::size_t>(m_crossfadeClipIndex)] == _skin.GetCurrentClipName())
            {
                // 同じJumpを手動で再指定した場合も、移動テスト用の倍率を残さない。
                _renderer.PlayClip(_skin.GetCurrentClipName(), m_isLooping, _skin.GetTimeSeconds());
            }
            m_previewDriveMode = PREVIEW_DRIVE_MODE::MANUAL;
            m_previewJumpAnimation = {};
            m_previewJumpHeight = 0.0f;
            m_previewJumpVelocity = 0.0f;
            _renderer.SetAnimationPlaying(true);
            _renderer.CrossFadeTo(
                names[static_cast<std::size_t>(m_crossfadeClipIndex)],
                m_isLooping,
                m_crossfadeSeconds);
        }
    }
}

/** @brief WASD駆動のプレビュー入力と現在の再生状態を描画します。 @param[in,out] _renderer 操作対象のモデル描画Componentです。 @param[in] _skin 再生状態を表示するスキンです。 */
void AnimationEditorSystem::DrawPreviewInputPanel(
    ModelRendererComponent& _renderer,
    const SkinnedModelInstance& _skin)
{
    ImGui::SeparatorText("移動テスト");
    bool isDriveWithInput = m_previewDriveMode == PREVIEW_DRIVE_MODE::LOCOMOTION;
    if (ImGui::Checkbox("入力で操作 (WASD)##DriveWithInput", &isDriveWithInput))
    {
        if (isDriveWithInput)
        {
            m_previewDriveMode = PREVIEW_DRIVE_MODE::LOCOMOTION;
            _renderer.SetAnimationPlaying(true);
        }
        else
        {
            m_previewDriveMode = PREVIEW_DRIVE_MODE::MANUAL;
        }
    }
    ImGui::SliderFloat("照準の上下##AimPitchPreview", &m_previewAimPitchDegrees, -75.0f, 85.0f, "%.1f 度");
    ImGui::SliderFloat("押下中の移動速度##MoveSpeed", &m_moveSpeed, 0.0f, 8.0f);
    ImGui::Checkbox("移動方向を向く##FaceMoveDirection", &m_isFacingMoveDirection);
    ImGui::TextUnformatted(
        "キー: WASD = 移動   RMB = ADS   C / Ctrl = しゃがむ   Space = ジャンプ   R = リロード");
    ImGui::TextUnformatted(
        "(ImGuiが入力を取得中はキーボード/マウス入力を無視します。)");

    const bool isManualMode = m_previewDriveMode == PREVIEW_DRIVE_MODE::MANUAL;
    ImGui::BeginDisabled(isManualMode);
    ImGui::Checkbox("接地状態 (上書き)##GroundedOverride", &m_isGroundedOverride);
    ImGui::SameLine();
    ImGui::Checkbox("しゃがみ状態 (上書き)##CrouchingOverride", &m_isCrouching);
    ImGui::Checkbox("照準状態 (上書き)##AimingOverride", &m_isAiming);
    ImGui::SameLine();
    ImGui::Checkbox("リロード状態 (上書き)##ReloadingOverride", &m_isReloading);
    ImGui::TextUnformatted(
        "Spaceを押すと踏み切り・空中・着地を順に再生します。接地状態の上書き中はジャンプしません。");
    ImGui::EndDisabled();

    UpdatePreview();
    ImGui::BeginDisabled(isManualMode);
    ImGui::Text("状態: 速度=%.2f  方向=%s  前後=%.2f  左右=%.2f",
        m_inputSpeed,
        m_previewDirection.c_str(),
        m_previewForwardSpeed,
        m_previewStrafeSpeed);
    const auto yesNoLabel = [](bool _value)
    {
        if (_value)
        {
            return "はい";
        }
        return "いいえ";
    };
    ImGui::Text("接地=%s  しゃがみ=%s  照準=%s  リロード=%s",
        yesNoLabel(m_previewIsGrounded), yesNoLabel(m_previewIsCrouching),
        yesNoLabel(m_previewIsAiming), yesNoLabel(m_previewIsReloading));
    ImGui::Text("要求クリップ: %s", m_requestedClip.c_str());
    if (m_fallbackChainText.empty())
    {
        ImGui::Text("再生中クリップ: %s", m_playingClip.c_str());
    }
    else
    {
        ImGui::Text("再生中クリップ: %s (フォールバック: %s)",
            m_playingClip.c_str(), m_fallbackChainText.c_str());
    }
    ImGui::EndDisabled();
    if (isManualMode)
    {
        ImGui::TextUnformatted("手動モード: 再生/ブレンドでクリップを操作します。");
    }
    ImGui::Text("現在: %s (%.3f / %.3f 秒)",
        _skin.GetCurrentClipName().c_str(), _skin.GetTimeSeconds(), _skin.GetDurationSeconds());
}

/** @brief モデルの位置、ヨー、スケールの表示設定を描画します。 @param[in,out] _renderer 変更した表示設定の適用先です。 */
void AnimationEditorSystem::DrawPresentationPanel(ModelRendererComponent& _renderer)
{
    ImGui::PushID("Presentation");
    ImGui::SeparatorText("表示設定");
    bool isPresentationChanged = false;
    if (ImGui::DragFloat3(
        "位置オフセット##PresentationPosition",
        &m_presentation.m_positionOffset.x,
        POSITION_OFFSET_DRAG_SPEED))
    {
        isPresentationChanged = true;
    }
    if (ImGui::DragFloat("ヨー角オフセット(度)##PresentationYaw", &m_presentation.m_yawOffsetDegrees, 1.0f))
    {
        isPresentationChanged = true;
    }
    if (ImGui::DragFloat(
        "均一スケール##PresentationScale",
        &m_presentation.m_uniformScale,
        PRESENTATION_SCALE_DRAG_SPEED,
        PRESENTATION_SCALE_MIN,
        PRESENTATION_SCALE_MAX,
        "%.4f",
        ImGuiSliderFlags_Logarithmic))
    {
        isPresentationChanged = true;
    }
    m_presentation.m_uniformScale = (std::clamp)(
        m_presentation.m_uniformScale,
        PRESENTATION_SCALE_MIN,
        PRESENTATION_SCALE_MAX);
    if (isPresentationChanged)
    {
        _renderer.SetPresentation(m_presentation);
        UpdatePresentationCode();
    }
    if (ImGui::Button("コードをコピー##CopyPresentationCode"))
    {
        UpdatePresentationCode();
        ImGui::SetClipboardText(m_presentationCodeText.c_str());
    }
    if (ImGui::Button("表示設定を保存##SavePresentation"))
    {
        SavePresentation();
    }
    if (ImGui::Button("リセット##ResetPresentation"))
    {
        ResetPresentation();
    }
    std::array<char, 768> codeBuffer{};
    strncpy_s(codeBuffer.data(), codeBuffer.size(), m_presentationCodeText.c_str(), _TRUNCATE);
    ImGui::InputTextMultiline("##PresentationCode", codeBuffer.data(), codeBuffer.size(), ImVec2(-1.0f, 72.0f), ImGuiInputTextFlags_ReadOnly);
    ImGui::PopID();
}

/**
 * @brief アニメーション一覧とクリップ導入操作を専用ウィンドウへ描画します。
 */
void AnimationEditorSystem::RenderAnimationList()
{
    if (!m_isVisible)
    {
        return;
    }

    const PreviewContext preview = GetPreviewContext();
    ModelRendererComponent* renderer = preview.m_renderer;
    Model* model = preview.m_modelData;

    if (!m_fixedLayout.m_isValid)
    {
        return;
    }

    ApplyFixedPanelLayout(*ImGui::GetMainViewport(), m_fixedLayout.m_animationListPanel);
    ImGui::Begin("アニメーション一覧##AnimationList", nullptr, FIXED_PANEL_FLAGS);
    ImGui::TextUnformatted("モデル情報と利用可能なクリップを確認します。");
    ImGui::Text("対象モデル: %s", m_modelPath.c_str());
    ImGui::SeparatorText("モデル情報");
    if (model == nullptr)
    {
        ImGui::TextUnformatted("モデルが読み込まれていません。");
    }
    else
    {
        const std::vector<Model::SkeletonBone>& skeleton = model->GetSkeleton();
        const char* skinLabel = "なし";
        if (model->HasSkin())
        {
            skinLabel = "あり";
        }
        const char* rootName = "(なし)";
        if (!skeleton.empty())
        {
            rootName = skeleton.front().m_name.c_str();
        }
        ImGui::Text("スキン: %s   ボーン数: %zu   ルート: %s", skinLabel, skeleton.size(), rootName);
        ImGui::SeparatorText("アニメーションファイル指定");
        ImGui::TextUnformatted(
            "クリップごとに使用する外部ファイルを指定できます。空欄は従来の自動検索を使います。");
        DrawAnimationSourceCatalog(*renderer, *model);
        ImGui::SeparatorText("クリップ一覧");
        if (ImGui::BeginTable("AnimationClipInfoList", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("クリップ");
            ImGui::TableSetupColumn("秒数");
            ImGui::TableSetupColumn("移動チャンネル");
            ImGui::TableSetupColumn("全チャンネル");
            ImGui::TableHeadersRow();
            for (const std::string& clipName : model->GetClipNames())
            {
                const Model::AnimationClip* clip = model->FindClip(clipName);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(clipName.c_str());
                ImGui::TableSetColumnIndex(1);
                double durationSeconds = 0.0;
                if (clip != nullptr)
                {
                    durationSeconds = clip->m_durationSeconds;
                }
                ImGui::Text("%.3f", durationSeconds);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%zu", model->GetClipMovingChannelCount(clipName));
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%zu", model->GetClipChannelCount(clipName));
            }
            ImGui::EndTable();
        }
        ImGui::SeparatorText("クリップ導入・武器設定");
        if (renderer != nullptr)
        {
            DrawClipCatalog(*renderer, *model);
        }
    }
    ImGui::End();
}

/**
 * @brief メインメニューバーの実際の下端を保存します。
 * @param[in] _menuBottom ImGui座標系のメニューバー下端です。
 */
void AnimationEditorSystem::SetMainMenuBottom(float _menuBottom)
{
    m_mainMenuBottom = _menuBottom;
}

// プレビューと地面グリッドの表示を切り替える関数
void AnimationEditorSystem::SetVisible(bool _isVisible)
{
    if (!_isVisible)
    {
        if (m_isGizmoDragging)
        {
            GameObject* object = GetPreviewObject();
            if (object != nullptr)
            {
                if (ModelRendererComponent* renderer = object->GetComponent<ModelRendererComponent>())
                {
                    renderer->SetAnimationPlaying(m_wasPlayingBeforeGizmoDrag);
                }
            }
        }
        m_gizmo.CancelDrag();
        m_hasWorldGizmoDrag = false;
        m_isGizmoDragging = false;
        m_runtime.SetEditorCameraKeyboardSuppressed(false);
    }
    m_isVisible = _isVisible;
    m_runtime.SetWorldGridVisible(!_isVisible || m_showGroundGrid);
    GameObject* object = GetPreviewObject();
    if (object != nullptr)
    {
        if (RendererComponent* renderer = object->GetComponent<RendererComponent>())
        {
            renderer->SetEnabled(_isVisible);
        }
    }
}

// プレビュー用GameObjectを破棄する関数
void AnimationEditorSystem::Shutdown()
{
    if (m_isGizmoDragging)
    {
        GameObject* object = GetPreviewObject();
        if (object != nullptr)
        {
            if (ModelRendererComponent* renderer = object->GetComponent<ModelRendererComponent>())
            {
                renderer->SetAnimationPlaying(m_wasPlayingBeforeGizmoDrag);
            }
        }
    }
    m_gizmo.CancelDrag();
    m_hasWorldGizmoDrag = false;
    m_isGizmoDragging = false;
    m_runtime.SetEditorCameraKeyboardSuppressed(false);
    if (IsValidObjectId(m_previewObjectId))
    {
        m_runtime.GetWorld().DestroyObject(m_previewObjectId);
    }
    m_previewObjectId = INVALID_OBJECT_ID;
    m_runtime.SetWorldGridVisible(true);
}
