#include "AnimationEditorSystem.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <iomanip>
#include <sstream>

#include "AnimationEditorSystemInternal.h"
#include "HKClientRuntime/Application/Runtime/ClientRuntime.h"
#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "13-Render/Core/Model.h"
#include "13-Render/Core/SkinnedModelInstance.h"
#include "99-ThirdParty/Include/imgui/imgui.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/AttachmentOffsetStore.h"
#include "10-Resource/ModelPresentationStore.h"
#include "10-Resource/ResourcePaths.h"

// 武器・ボーン・表示補正の編集と保存状態。

using AnimationEditorDetail::NormalizeClipName;
using AnimationEditorDetail::FindClipAttachmentSetting;
using AnimationEditorDetail::PRESENTATION_SCALE_MIN;
using AnimationEditorDetail::PRESENTATION_SCALE_MAX;
using AnimationEditorDetail::PRESENTATION_SCALE_DRAG_SPEED;
using AnimationEditorDetail::POSITION_OFFSET_DRAG_SPEED;
using AnimationEditorDetail::DEFAULT_WEAPON_MODEL_PATH;

namespace
{
    // アタッチメント候補として扱える拡張子か確認する関数
    bool IsAttachmentModelExtension(const std::filesystem::path& _path)
    {
        std::string extension = _path.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char _character)
            {
                return static_cast<char>(std::tolower(_character));
            });
        return extension == ".fbx" || extension == ".obj" || extension == ".x";
    }
}

// Data/Models以下のアタッチメント候補モデルを収集する関数
void AnimationEditorSystem::RefreshAttachmentModelCandidates()
{
    m_attachmentModelCandidates.clear();
    m_animationCandidates.clear();
    m_animationCandidatesTruncated = false;
    m_selectedAttachmentModelIndex = -1;

    const std::filesystem::path dataPath = DataPathResolver::Resolve("Data");
    const std::filesystem::path modelsPath = DataPathResolver::Resolve("Data/Models");
    std::error_code errorCode;
    const std::filesystem::recursive_directory_iterator end;
    std::filesystem::recursive_directory_iterator iterator(
        modelsPath,
        std::filesystem::directory_options::skip_permission_denied,
        errorCode);
    while (iterator != end && !errorCode)
    {
        const std::filesystem::directory_entry& entry = *iterator;
        const bool isRegularFile = entry.is_regular_file(errorCode);
        if (isRegularFile && IsAttachmentModelExtension(entry.path()))
        {
            const std::filesystem::path relativePath =
                std::filesystem::relative(entry.path(), dataPath, errorCode);
            if (!errorCode)
            {
                const std::string candidate =
                    (std::filesystem::path("Data") / relativePath).generic_string();
                if (m_attachmentModelCandidates.size() < 512)
                {
                    m_attachmentModelCandidates.push_back(candidate);
                }
                if (m_animationCandidates.size() < 512)
                {
                    m_animationCandidates.push_back(candidate);
                }
                else
                {
                    m_animationCandidatesTruncated = true;
                }
            }
        }
        errorCode.clear();
        iterator.increment(errorCode);
    }

    std::sort(m_attachmentModelCandidates.begin(), m_attachmentModelCandidates.end());
    m_attachmentModelCandidates.erase(
        std::unique(m_attachmentModelCandidates.begin(), m_attachmentModelCandidates.end()),
        m_attachmentModelCandidates.end());
    std::sort(m_animationCandidates.begin(), m_animationCandidates.end(), [](const auto& _left, const auto& _right)
    {
        const auto leftAnim = ResourcePaths::NormalizeKey(_left).find("/anim/") != std::string::npos;
        const auto rightAnim = ResourcePaths::NormalizeKey(_right).find("/anim/") != std::string::npos;
        if (leftAnim != rightAnim)
        {
            return leftAnim > rightAnim;
        }
        return _left < _right;
    });
    m_animationCandidates.erase(std::unique(m_animationCandidates.begin(), m_animationCandidates.end()), m_animationCandidates.end());
}

// 武器アタッチメントの調整UIを描画する関数
void AnimationEditorSystem::DrawAttachmentPanel(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    ImGui::SeparatorText("アタッチメント");
    GIZMO_SPACE_MODE currentGizmoSpace = m_weaponGizmoSpace;
    if (m_gizmoTarget == GIZMO_TARGET::BONE)
    {
        currentGizmoSpace = m_boneGizmoSpace;
    }
    const char* spaceLabel = "ワールド";
    if (currentGizmoSpace == GIZMO_SPACE_MODE::LOCAL)
    {
        spaceLabel = "ローカル";
    }
    ImGui::Text(
        "ギズモ: 1 移動 / 2 回転 / 3 拡縮 / X ローカル-ワールド / Shift スナップ  [Space: %s]",
        spaceLabel);
    ImGui::PushID("Attachment");
    ModelRendererComponent::Attachment* attachment = _renderer.FindAttachment("Weapon");
    if (attachment == nullptr)
    {
        ImGui::TextUnformatted("武器アタッチメントを利用できません。");
        ImGui::PopID();
        return;
    }
    // 適用待ちの旧姿勢を編集してから破棄してしまわないよう、切り替え完了まで入力を待ちます。
    ApplyClipAttachmentToPreview(_renderer);
    if (m_isApplyingClipAttachment && _renderer.Skin() != nullptr
        && _renderer.Skin()->GetCurrentClipName() != m_appliedClipAttachmentClip)
    {
        ImGui::TextDisabled("クリップの武器姿勢を切り替えています。");
        ImGui::PopID();
        return;
    }
    bool isWeaponPoseChanged = false;

    m_selectedAttachmentModelIndex = -1;
    for (std::size_t index = 0; index < m_attachmentModelCandidates.size(); ++index)
    {
        if (m_attachmentModelCandidates[index] == attachment->m_modelPath)
        {
            m_selectedAttachmentModelIndex = static_cast<int>(index);
            break;
        }
    }
    const char* currentModelPath = "なし";
    if (m_selectedAttachmentModelIndex >= 0)
    {
        currentModelPath = m_attachmentModelCandidates[static_cast<std::size_t>(m_selectedAttachmentModelIndex)].c_str();
    }
    else if (!attachment->m_modelPath.empty())
    {
        currentModelPath = attachment->m_modelPath.c_str();
    }
    if (ImGui::BeginCombo("モデル##AttachmentModel", currentModelPath))
    {
        for (std::size_t index = 0; index < m_attachmentModelCandidates.size(); ++index)
        {
            const bool isSelected = m_selectedAttachmentModelIndex == static_cast<int>(index);
            if (ImGui::Selectable(m_attachmentModelCandidates[index].c_str(), isSelected))
            {
                const std::string& selectedModelPath = m_attachmentModelCandidates[index];
                if (_renderer.SetAttachmentModel("Weapon", selectedModelPath))
                {
                    isWeaponPoseChanged = true;
                    m_hasWeaponUndo = false;
                    m_selectedAttachmentModelIndex = static_cast<int>(index);
                    strncpy_s(
                        m_attachmentModelPath.data(),
                        m_attachmentModelPath.size(),
                        selectedModelPath.c_str(),
                        _TRUNCATE);
                    m_statusMessage = "アタッチメントモデルを変更しました。";
                }
                else
                {
                    m_statusMessage = "アタッチメントモデルの読み込みに失敗しました。";
                }
            }
            if (isSelected)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::InputText("モデルパス##AttachmentModelPath", m_attachmentModelPath.data(), m_attachmentModelPath.size());
    if (ImGui::Button("適用##ApplyAttachmentModel"))
    {
        if (_renderer.SetAttachmentModel("Weapon", m_attachmentModelPath.data()))
        {
            isWeaponPoseChanged = true;
            m_hasWeaponUndo = false;
            m_statusMessage = "アタッチメントモデルを変更しました。";
        }
        else
        {
            m_statusMessage = "アタッチメントモデルの読み込みに失敗しました。";
        }
    }
    if (ImGui::Button("更新##RefreshAttachmentModels"))
    {
        RefreshAttachmentModelCandidates();
    }

    ImGui::TextUnformatted("ギズモ空間");
    if (ImGui::RadioButton(
        "ローカル##AttachmentGizmoLocal",
        m_weaponGizmoSpace == GIZMO_SPACE_MODE::LOCAL))
    {
        m_weaponGizmoSpace = GIZMO_SPACE_MODE::LOCAL;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(
        "ワールド##AttachmentGizmoWorld",
        m_weaponGizmoSpace == GIZMO_SPACE_MODE::WORLD))
    {
        m_weaponGizmoSpace = GIZMO_SPACE_MODE::WORLD;
    }

    std::string poseClip;
    if (_renderer.Skin())
    {
        poseClip = _renderer.Skin()->GetCurrentClipName();
    }
    ImGui::TextWrapped("保存対象モデル: %s", m_modelPath.c_str());
    const char* poseClipLabel = "未選択";
    if (!poseClip.empty())
    {
        poseClipLabel = poseClip.c_str();
    }
    ImGui::Text("保存対象クリップ: %s", poseClipLabel);
    ImGui::TextDisabled("位置・回転の編集は、このモデルとクリップの組み合わせに保存します。");
    auto* poseSetting = FindClipAttachmentSetting(m_clipAttachmentSettings, poseClip);
    bool dedicated = poseSetting && poseSetting->m_hasPoseOverride;
    bool isPoseSettingChanged = false;
    if (!poseClip.empty())
    {
        isPoseSettingChanged = ImGui::Checkbox("このクリップ専用の姿勢にする##ClipPose", &dedicated);
    }
    if (isPoseSettingChanged)
    {
        if (!poseSetting)
        {
            m_clipAttachmentSettings.push_back({ poseClip, attachment->m_isVisible, {} });
            poseSetting = &m_clipAttachmentSettings.back();
        }
        poseSetting->m_hasPoseOverride = dedicated;
        if (dedicated)
        {
            poseSetting->m_pose = _renderer.GetAttachmentPose("Weapon");
        }
        else
        {
            _renderer.ApplyAttachmentPose("Weapon", m_defaultWeaponPose);
        }
    }
    const auto& skeleton = _model.GetSkeleton();
    int selectedBoneIndex = attachment->m_socketBoneIndex;
    if (selectedBoneIndex < 0 || static_cast<std::size_t>(selectedBoneIndex) >= skeleton.size())
    {
        selectedBoneIndex = -1;
        for (std::size_t index = 0; index < skeleton.size(); ++index)
        {
            if (skeleton[index].m_name == attachment->m_socketBoneName)
            {
                selectedBoneIndex = static_cast<int>(index);
                attachment->m_socketBoneName = skeleton[index].m_name;
                attachment->m_socketBoneIndex = selectedBoneIndex;
                break;
            }
        }
        if (selectedBoneIndex < 0 && !skeleton.empty())
        {
            selectedBoneIndex = 0;
        }
    }
    const char* currentBoneName = "なし";
    if (!skeleton.empty() && selectedBoneIndex >= 0
        && static_cast<std::size_t>(selectedBoneIndex) < skeleton.size())
    {
        currentBoneName = skeleton[static_cast<std::size_t>(selectedBoneIndex)].m_name.c_str();
    }
    if (ImGui::BeginCombo("ソケットボーン##SocketBone", currentBoneName))
    {
        for (std::size_t index = 0; index < skeleton.size(); ++index)
        {
            const bool isSelected = selectedBoneIndex == static_cast<int>(index);
            if (ImGui::Selectable(skeleton[index].m_name.c_str(), isSelected))
            {
                isWeaponPoseChanged = true;
                selectedBoneIndex = static_cast<int>(index);
                attachment->m_socketBoneName = skeleton[index].m_name;
                attachment->m_socketBoneIndex = selectedBoneIndex;
            }
            if (isSelected)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    if (ImGui::DragFloat3(
        "位置オフセット##AttachmentPosition",
        &attachment->m_positionOffset.x,
        POSITION_OFFSET_DRAG_SPEED))
    {
        isWeaponPoseChanged = true;
    }
    if (ImGui::DragFloat3(
        "回転オイラー角(度)##AttachmentRotation",
        &attachment->m_rotationEulerDegrees.x,
        0.5f))
    {
        isWeaponPoseChanged = true;
    }
    if (ImGui::DragFloat(
        "均一スケール##AttachmentScale",
        &attachment->m_uniformScale,
        PRESENTATION_SCALE_DRAG_SPEED,
        PRESENTATION_SCALE_MIN,
        PRESENTATION_SCALE_MAX,
        "%.4f",
        ImGuiSliderFlags_Logarithmic))
    {
        isWeaponPoseChanged = true;
    }
    attachment->m_uniformScale = (std::clamp)(
        attachment->m_uniformScale,
        PRESENTATION_SCALE_MIN,
        PRESENTATION_SCALE_MAX);
    if (ImGui::Checkbox("本体スケールを継承##InheritBodyScale", &attachment->m_isInheritingBodyScale))
    {
        isWeaponPoseChanged = true;
    }
    ImGui::SetItemTooltip("Off: 本体の Uniform Scale を変えても武器の見た目は変わりません。");
    if (m_isApplyingClipAttachment)
    {
        ImGui::BeginDisabled();
    }
    ImGui::Checkbox("表示##AttachmentVisible", &attachment->m_isVisible);
    if (m_isApplyingClipAttachment)
    {
        ImGui::EndDisabled();
    }
    if (m_isApplyingClipAttachment)
    {
        ImGui::TextUnformatted("クリップ別設定を適用中です。");
    }
    else
    {
        ImGui::TextUnformatted("編集中は手動の表示状態を使用します。");
    }
    if (isWeaponPoseChanged)
    {
        CaptureWeaponPose(_renderer, true);
    }
    if (ImGui::Button("このクリップの武器姿勢を保存##Attachment"))
    {
        SaveAttachment(_renderer);
    }
    if (ImGui::Button("既定姿勢を保存##DefaultAttachment"))
    {
        SaveDefaultWeaponPose(_renderer);
    }
    if (ImGui::Button("リセット##Attachment"))
    {
        ResetAttachment(_renderer, _model);
    }
    ImGui::PopID();
}

// 選択中ボーンの補正UIを描画する関数
void AnimationEditorSystem::DrawBoneCorrectionPanel(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    ImGui::SeparatorText("ボーン補正");
    ImGui::PushID("BoneCorrection");
    ImGui::TextUnformatted("ギズモ空間");
    if (ImGui::RadioButton(
        "ローカル##BoneGizmoLocal",
        m_boneGizmoSpace == GIZMO_SPACE_MODE::LOCAL))
    {
        m_boneGizmoSpace = GIZMO_SPACE_MODE::LOCAL;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(
        "ワールド##BoneGizmoWorld",
        m_boneGizmoSpace == GIZMO_SPACE_MODE::WORLD))
    {
        m_boneGizmoSpace = GIZMO_SPACE_MODE::WORLD;
    }
    SkinnedModelInstance* skin = _renderer.Skin();
    const auto& skeleton = _model.GetSkeleton();
    if (skin == nullptr || m_selectedBoneIndex < 0
        || static_cast<std::size_t>(m_selectedBoneIndex) >= skeleton.size()
        || !skeleton[static_cast<std::size_t>(m_selectedBoneIndex)].m_hasVertexWeight)
    {
        ImGui::TextUnformatted("補正を編集するにはスケルトンの関節をクリックしてください。");
        if (ImGui::Button("武器ギズモを選択##SelectWeaponGizmo"))
        {
            m_selectedBoneIndex = -1;
            m_selectedBoneCorrection = {};
            m_gizmoTarget = GIZMO_TARGET::WEAPON;
        }
        ImGui::PopID();
        return;
    }

    const std::size_t boneIndex = static_cast<std::size_t>(m_selectedBoneIndex);
    const std::string& boneName = skeleton[boneIndex].m_name;
    ImGui::Text("選択中: %s", boneName.c_str());
    bool isChanged = false;
    if (ImGui::DragFloat3(
        "位置オフセット##BonePosition",
        &m_selectedBoneCorrection.m_positionOffset.x,
        POSITION_OFFSET_DRAG_SPEED))
    {
        isChanged = true;
    }
    if (ImGui::DragFloat3(
        "回転オイラー角(度)##BoneRotation",
        &m_selectedBoneCorrection.m_rotationEulerDegrees.x,
        0.5f))
    {
        isChanged = true;
    }
    if (isChanged)
    {
        skin->SetBoneCorrection(boneName, m_selectedBoneCorrection);
    }
    if (ImGui::Button("保存##BoneCorrection"))
    {
        SaveBoneCorrection(_renderer, _model);
    }
    if (ImGui::Button("リセット##BoneCorrection"))
    {
        ResetBoneCorrection(_renderer, _model);
    }
    if (ImGui::Button("武器ギズモを選択##SelectWeaponGizmo"))
    {
        m_selectedBoneIndex = -1;
        m_selectedBoneCorrection = {};
        m_gizmoTarget = GIZMO_TARGET::WEAPON;
    }
    ImGui::TextUnformatted("ボーンのスケール補正には対応していません。");
    ImGui::PopID();
}

// 選択中ボーンの補正をストアへ保存する関数
void AnimationEditorSystem::SaveBoneCorrection(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    if (m_selectedBoneIndex < 0
        || static_cast<std::size_t>(m_selectedBoneIndex) >= _model.GetSkeleton().size())
    {
        m_statusMessage = "ウェイト付きボーンが選択されていません。";
        return;
    }

    const Model::SkeletonBone& bone = _model.GetSkeleton()[
        static_cast<std::size_t>(m_selectedBoneIndex)];
    if (!bone.m_hasVertexWeight || _renderer.Skin() == nullptr)
    {
        m_statusMessage = "ウェイト付きボーンが選択されていません。";
        return;
    }
    BoneCorrectionStore store;
    store.Upsert(m_modelPath, bone.m_name, m_selectedBoneCorrection);
    const bool saved = store.Save();
    if (saved)
    {
        (void)SaveCurrentModelSelection();
        m_statusMessage = "ボーン補正を保存しました。";
    }
    else
    {
        m_statusMessage = "ボーン補正の保存に失敗しました。";
    }
}

// 選択中ボーンの補正を保存値または既定値へ戻す関数
void AnimationEditorSystem::ResetBoneCorrection(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    if (m_selectedBoneIndex < 0
        || static_cast<std::size_t>(m_selectedBoneIndex) >= _model.GetSkeleton().size())
    {
        m_statusMessage = "ウェイト付きボーンが選択されていません。";
        return;
    }

    const Model::SkeletonBone& bone = _model.GetSkeleton()[
        static_cast<std::size_t>(m_selectedBoneIndex)];
    SkinnedModelInstance* skin = _renderer.Skin();
    if (!bone.m_hasVertexWeight || skin == nullptr)
    {
        m_statusMessage = "ウェイト付きボーンが選択されていません。";
        return;
    }
    BoneCorrectionStore store;
    const BoneCorrection* stored = store.Find(m_modelPath, bone.m_name);
    if (stored != nullptr)
    {
        m_selectedBoneCorrection = *stored;
    }
    else
    {
        m_selectedBoneCorrection = BoneCorrection{};
    }
    if (stored != nullptr)
    {
        skin->SetBoneCorrection(bone.m_name, m_selectedBoneCorrection);
    }
    else
    {
        skin->ClearBoneCorrection(bone.m_name);
    }
    if (stored != nullptr)
    {
        m_statusMessage = "ボーン補正をリセットしました。";
    }
    else
    {
        m_statusMessage = "ボーン補正を既定値に戻しました。";
    }
}

// 現在の武器アタッチメント補正を保存する関数
void AnimationEditorSystem::SaveAttachment(ModelRendererComponent& _renderer)
{
    std::string clipName;
    if (_renderer.Skin())
    {
        clipName = _renderer.Skin()->GetCurrentClipName();
    }
    if (clipName.empty() || clipName.find('|') != std::string::npos)
    {
        m_poseStatus = "現在のクリップ名を保存先に使用できません。";
        return;
    }
    if (!AttachmentOffsetStore::IsValidPose(_renderer.GetAttachmentPose("Weapon")))
    {
        m_poseStatus = "武器姿勢に保存できない数値またはソケット名が含まれています。";
        return;
    }
    ApplyClipAttachmentToPreview(_renderer);
    if (!CaptureWeaponPose(_renderer, true))
    {
        m_poseStatus = "クリップ切り替えの反映を待ってから保存してください。";
        return;
    }
    const ClipAttachmentSetting* setting = FindClipAttachmentSetting(
        m_clipAttachmentSettings, clipName);
    if (setting == nullptr || !setting->m_hasPoseOverride)
    {
        m_poseStatus = "現在のクリップ姿勢を取得できません。";
        return;
    }
    if (!AttachmentOffsetStore::IsValidPose(setting->m_pose))
    {
        m_poseStatus = "現在のクリップ姿勢に保存できない数値またはソケット名が含まれています。";
        return;
    }
    if (SaveClipAttachments())
    {
        m_poseStatus = "現在のクリップの武器姿勢を保存しました。";
    }
    else
    {
        m_poseStatus = "現在のクリップの武器姿勢を保存できませんでした。";
    }
}

/** @brief 現在の武器姿勢をモデル共通の既定値として保存します。 @param[in] _renderer 保存対象です。 */
void AnimationEditorSystem::SaveDefaultWeaponPose(ModelRendererComponent& _renderer)
{
    if (_renderer.FindAttachment("Weapon") == nullptr)
    {
        m_poseStatus = "武器アタッチメントを利用できません。";
        return;
    }
    const AttachmentOffset pose = _renderer.GetAttachmentPose("Weapon");
    if (!AttachmentOffsetStore::IsValidPose(pose))
    {
        m_poseStatus = "武器姿勢に保存できない数値またはソケット名が含まれています。";
        return;
    }
    m_defaultWeaponPose = pose;
    m_defaultAttachmentModelPath = pose.m_attachmentModelPath;
    AttachmentOffsetStore store(m_attachmentOffsetFilePath);
    store.Upsert(m_modelPath, "Weapon", m_defaultWeaponPose);
    const bool saved = store.Save();
    if (saved)
    {
        m_savedEditState[1] = GetEditState()[1];
        (void)SaveCurrentModelSelection();
    }
    if (saved)
    {
        m_poseStatus = "武器の既定姿勢を保存しました。";
    }
    else
    {
        m_poseStatus = "アタッチメントの保存に失敗しました。";
    }
}

// 保存済み武器アタッチメント補正を再読み込みする関数
void AnimationEditorSystem::ResetAttachment(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    ModelRendererComponent::Attachment* attachment = _renderer.FindAttachment("Weapon");
    if (attachment == nullptr)
    {
        m_statusMessage = "武器アタッチメントを利用できません。";
        return;
    }

    AttachmentOffsetStore store(m_attachmentOffsetFilePath);
    const AttachmentOffset* stored = store.Find(m_modelPath, "Weapon");
    std::string storedModelPath = DEFAULT_WEAPON_MODEL_PATH;
    if (stored != nullptr && !stored->m_attachmentModelPath.empty())
    {
        storedModelPath = stored->m_attachmentModelPath;
    }
    bool isModelRestored = attachment->m_modelPath == storedModelPath;
    if (!isModelRestored)
    {
        isModelRestored = _renderer.SetAttachmentModel("Weapon", storedModelPath);
    }
    if (stored != nullptr)
    {
        attachment->m_socketBoneName = stored->m_socketBoneName;
        attachment->m_positionOffset = stored->m_positionOffset;
        attachment->m_rotationEulerDegrees = stored->m_rotationEulerDegrees;
        attachment->m_uniformScale = stored->m_uniformScale;
        attachment->m_isInheritingBodyScale = stored->m_isInheritingBodyScale;
    }
    else
    {
        attachment->m_socketBoneName = "mixamorig:RightHand";
        attachment->m_positionOffset = Vector3{};
        attachment->m_rotationEulerDegrees = Vector3{};
        attachment->m_uniformScale = 1.0f;
        attachment->m_isInheritingBodyScale = true;
    }
    attachment->m_socketBoneIndex = _model.FindBoneIndex(attachment->m_socketBoneName);
    strncpy_s(
        m_attachmentModelPath.data(),
        m_attachmentModelPath.size(),
        attachment->m_modelPath.c_str(),
        _TRUNCATE);
    m_defaultAttachmentModelPath = attachment->m_modelPath;
    if (stored != nullptr)
    {
        m_defaultWeaponPose = *stored;
    }
    else
    {
        m_defaultWeaponPose = _renderer.GetAttachmentPose("Weapon");
    }
    std::string clipName;
    if (_renderer.Skin())
    {
        clipName = _renderer.Skin()->GetCurrentClipName();
    }
    if (!clipName.empty())
    {
        ClipAttachmentStore clipStore(m_clipAttachmentFilePath);
        const ClipAttachmentSetting* storedClip = clipStore.Find(m_modelPath, "Weapon", clipName);
        auto current = FindClipAttachmentSetting(m_clipAttachmentSettings, clipName);
        if (storedClip != nullptr)
        {
            if (current != nullptr)
            {
                *current = *storedClip;
            }
            else
            {
                m_clipAttachmentSettings.push_back(*storedClip);
            }
        }
        else if (current != nullptr)
        {
            m_clipAttachmentSettings.erase(
                std::remove_if(
                    m_clipAttachmentSettings.begin(), m_clipAttachmentSettings.end(),
                    [&clipName](const ClipAttachmentSetting& _setting)
                    {
                        return NormalizeClipName(_setting.m_clipName) == NormalizeClipName(clipName);
                    }),
                m_clipAttachmentSettings.end());
        }
    }
    m_appliedClipAttachmentClip.clear();
    ApplyClipAttachmentToPreview(_renderer);
    if (!isModelRestored)
    {
        m_statusMessage = "アタッチメントモデルの読み込みに失敗しました。";
    }
    else if (stored != nullptr)
    {
        m_statusMessage = "アタッチメントをリセットしました。";
    }
    else
    {
        m_statusMessage = "アタッチメントを既定値に戻しました。";
    }
}

// 表示補正値をコード片へ変換する関数
void AnimationEditorSystem::UpdatePresentationCode()
{
    std::ostringstream stream;
    stream << std::fixed << std::setprecision(4)
        << "positionOffset = { " << m_presentation.m_positionOffset.x << "f, "
        << m_presentation.m_positionOffset.y << "f, " << m_presentation.m_positionOffset.z << "f };\n"
        << "yawOffsetDegrees = " << m_presentation.m_yawOffsetDegrees << "f;\n"
        << "uniformScale = " << m_presentation.m_uniformScale << "f;";
    m_presentationCodeText = stream.str();
}

// 現在の表示補正値をストアへ保存する関数
void AnimationEditorSystem::SavePresentation()
{
    ModelPresentationStore store(m_presentationFilePath);
    store.Upsert(m_modelPath, m_presentation);
    const bool saved = store.Save();
    if (saved)
    {
        m_savedEditState[0] = GetEditState()[0];
        (void)SaveCurrentModelSelection();
    }
    if (saved)
    {
        m_presentationStatus = "表示設定を保存しました。";
    }
    else
    {
        m_presentationStatus = "表示設定の保存に失敗しました。";
    }
}

// 入力パスに対応する表示補正値を再読み込みする関数
void AnimationEditorSystem::ResetPresentation()
{
    ModelPresentationStore store(m_presentationFilePath);
    if (store.Find(m_modelPath) != nullptr)
    {
        m_presentation = *store.Find(m_modelPath);
    }
    else
    {
        m_presentation = ModelPresentation{};
    }
    if (GameObject* object = GetPreviewObject())
    {
        if (ModelRendererComponent* renderer = object->GetComponent<ModelRendererComponent>())
        {
            renderer->SetPresentation(m_presentation);
        }
    }
    UpdatePresentationCode();
}

/** @brief 武器姿勢の編集結果を現在の編集先に保持します。 @param[in] _renderer 編集対象です。 */
bool AnimationEditorSystem::CaptureWeaponPose(
    ModelRendererComponent& _renderer,
    bool _createClipOverride)
{
    const ModelRendererComponent::Attachment* attachment = _renderer.FindAttachment("Weapon");
    std::string clip;
    if (_renderer.Skin())
    {
        clip = _renderer.Skin()->GetCurrentClipName();
    }
    // 自動適用中は切替直後の旧姿勢を新クリップへ誤って取り込まないよう待機します。
    // 手動適用中は画面に表示した姿勢を、明示した編集先のクリップへ保存します。
    if (attachment == nullptr || clip.empty()
        || (m_isApplyingClipAttachment && clip != m_appliedClipAttachmentClip))
    {
        return false;
    }
    auto* setting = FindClipAttachmentSetting(m_clipAttachmentSettings, clip);
    if (setting == nullptr && _createClipOverride)
    {
        m_clipAttachmentSettings.push_back(
            { clip, attachment->m_isVisible, attachment->m_modelPath, true, _renderer.GetAttachmentPose("Weapon") });
        setting = &m_clipAttachmentSettings.back();
    }
    if (setting != nullptr && (!setting->m_hasPoseOverride && _createClipOverride))
    {
        setting->m_hasPoseOverride = true;
    }
    if (setting != nullptr && setting->m_hasPoseOverride)
    {
        setting->m_pose = _renderer.GetAttachmentPose("Weapon");
        setting->m_attachmentModelPath = attachment->m_modelPath;
        return true;
    }
    return false;
}

/** @brief 系統別に編集内容の比較用表現を生成します。 @return 各保存対象の状態です。 */
std::array<std::string, 4> AnimationEditorSystem::GetEditState() const
{
    std::array<std::ostringstream, 4> streams;
    // 姿勢の全保存成分を比較へ含めます。
    const auto writePose = [](std::ostream& _output, const AttachmentOffset& _pose)
    {
        _output << std::setprecision(9) << std::quoted(_pose.m_socketBoneName)
            << ' ' << _pose.m_positionOffset.x << ' ' << _pose.m_positionOffset.y << ' ' << _pose.m_positionOffset.z
            << ' ' << _pose.m_rotationEulerDegrees.x << ' ' << _pose.m_rotationEulerDegrees.y << ' ' << _pose.m_rotationEulerDegrees.z
            << ' ' << _pose.m_uniformScale << ' ' << _pose.m_isInheritingBodyScale << std::quoted(_pose.m_attachmentModelPath);
    };
    streams[0] << std::setprecision(9) << m_presentation.m_positionOffset.x << ' ' << m_presentation.m_positionOffset.y
        << ' ' << m_presentation.m_positionOffset.z << ' ' << m_presentation.m_yawOffsetDegrees << ' ' << m_presentation.m_uniformScale;
    writePose(streams[1], m_defaultWeaponPose);
    for (const auto& setting : m_clipAttachmentSettings)
    {
        streams[2] << std::quoted(setting.m_clipName) << setting.m_isVisible << std::quoted(setting.m_attachmentModelPath) << setting.m_hasPoseOverride;
        if (setting.m_hasPoseOverride)
        {
            writePose(streams[2], setting.m_pose);
        }
    }
    for (const auto& setting : m_animationSourceSettings)
    {
        streams[3] << std::quoted(setting.m_clipName) << std::quoted(setting.m_sourcePath);
    }
    return { streams[0].str(), streams[1].str(), streams[2].str(), streams[3].str() };
}

/** @brief 保存時の内容との違いを調べます。 @return 未保存の変更がある場合はtrueです。 */
bool AnimationEditorSystem::HasUnsavedChanges() const
{
    return GetEditState() != m_savedEditState;
}

/** @brief 独立した4系統を保存し、それぞれの結果を保持します。 @param[in,out] _renderer 保存するモデルです。 */
void AnimationEditorSystem::SaveAll(ModelRendererComponent& _renderer)
{
    (void)_renderer;
    SavePresentation();
    if (!AttachmentOffsetStore::IsValidPose(m_defaultWeaponPose))
    {
        m_poseStatus = "武器の既定姿勢に保存できない数値またはソケット名が含まれています。";
    }
    else
    {
        AttachmentOffsetStore store(m_attachmentOffsetFilePath);
        store.Upsert(m_modelPath, "Weapon", m_defaultWeaponPose);
        if (store.Save())
        {
            m_savedEditState[1] = GetEditState()[1];
            (void)SaveCurrentModelSelection();
            m_poseStatus = "武器の既定姿勢を保存しました。";
        }
        else
        {
            m_poseStatus = "Data/Models/AttachmentOffset.json に書き込めません。権限と空き容量を確認してください。";
        }
    }
    SaveClipAttachments();
    SaveAnimationSources();
}
