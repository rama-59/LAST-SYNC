#include "AnimationEditorSystem.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <string_view>
#include <unordered_set>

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
#include "10-Resource/ResourcePaths.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerAnimationResolver.h"

// クリップ一覧、ソースの導入、クリップ別の武器設定。

using AnimationEditorDetail::NormalizeClipName;
using AnimationEditorDetail::FindClipAttachmentSetting;
using AnimationEditorDetail::DEFAULT_WEAPON_MODEL_PATH;

/** @brief モデルのクリップ構成が変化した場合だけ、表示用クリップ一覧を更新します。 @param[in] _model 一覧の元になるモデルです。 */
void AnimationEditorSystem::RefreshClipCatalog(const Model& _model)
{
    const std::vector<std::string>& sourceNames = _model.GetClipNames();
    if (m_clipCatalogModel == &_model && m_clipCatalogSourceNames == sourceNames)
    {
        return;
    }

    m_clipCatalogModel = &_model;
    m_clipCatalogSourceNames = sourceNames;
    m_clipCatalog.clear();
    m_clipCatalog.reserve(PlayerAnimationResolver::PLAYER_CLIP_NAMES.size() + sourceNames.size());
    std::unordered_set<std::string> normalizedNames;
    const auto appendIfMissing = [this, &normalizedNames](const std::string& _clipName)
    {
        if (normalizedNames.insert(NormalizeClipName(_clipName)).second)
        {
            m_clipCatalog.push_back(_clipName);
        }
    };
    for (const std::string_view clipName : PlayerAnimationResolver::PLAYER_CLIP_NAMES)
    {
        appendIfMissing(std::string(clipName));
    }
    for (const std::string& clipName : sourceNames)
    {
        appendIfMissing(clipName);
    }
}

/** @brief 現在モデルのキャッシュ済みクリップ一覧を取得します。 @param[in] _model 一覧の元になるモデルです。 @return プレイヤー既定値とモデル登録値を統合した一覧です。 */
const std::vector<std::string>& AnimationEditorSystem::GetClipCatalog(const Model& _model)
{
    RefreshClipCatalog(_model);
    return m_clipCatalog;
}

// クリップ選択コンボを描画する関数
bool AnimationEditorSystem::DrawClipCombo(const char* _label, const char* _id, int& _index)
{
    GameObject* object = GetPreviewObject();
    const ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    const Model* model = nullptr;
    if (renderer != nullptr && renderer->GetModel() != nullptr)
    {
        model = renderer->GetModel().get();
    }
    if (model == nullptr)
    {
        return false;
    }
    const auto& names = model->GetClipNames();
    if (names.empty())
    {
        ImGui::Text("%s: なし", _label);
        return false;
    }
    _index = (std::clamp)(_index, 0, static_cast<int>(names.size() - 1));
    bool changed = false;
    const std::string comboLabel = std::string(_label) + "##" + _id;
    if (ImGui::BeginCombo(comboLabel.c_str(), names[static_cast<std::size_t>(_index)].c_str()))
    {
        for (std::size_t clipIndex = 0; clipIndex < names.size(); ++clipIndex)
        {
            const bool isSelected = _index == static_cast<int>(clipIndex);
            if (ImGui::Selectable(names[clipIndex].c_str(), isSelected))
            {
                _index = static_cast<int>(clipIndex);
                changed = true;
            }
            if (isSelected)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

// クリップごとのアニメーションソース指定を描画する関数
void AnimationEditorSystem::DrawAnimationSourceCatalog(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    ImGui::InputText("候補を検索##AnimationCandidateFilter", m_animationCandidateFilter.data(), m_animationCandidateFilter.size());
    ImGui::Checkbox("指定変更時に自動適用##AutoApplyAnimationSource", &m_autoApplyAnimationSources);
    if (m_animationCandidatesTruncated)
    {
        ImGui::TextUnformatted("候補が多すぎます（上限 512 件）");
    }
    if (ImGui::BeginTable(
            "AnimationSourceCatalog",
            4,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("クリップ", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("使用ファイル", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("ファイル状態", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("操作", ImGuiTableColumnFlags_WidthFixed, 180.0f);
        ImGui::TableHeadersRow();

        for (const std::string& clipName : GetClipCatalog(_model))
        {
            if (m_clipFilter[0] != '\0'
                && NormalizeClipName(clipName).find(NormalizeClipName(m_clipFilter.data())) == std::string::npos)
            {
                continue;
            }
            std::array<char, 512> sourceBuffer{};
            if (const AnimationSourceSetting* setting = FindAnimationSourceSetting(clipName))
            {
                strncpy_s(sourceBuffer.data(), sourceBuffer.size(), setting->m_sourcePath.c_str(), _TRUNCATE);
            }

            ImGui::PushID(clipName.c_str());
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(clipName.c_str());

            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##AnimationSourcePath", sourceBuffer.data(), sourceBuffer.size()))
            {
                m_animationSourcesDirty = true;
                const std::string sourcePath = sourceBuffer.data();
                AnimationSourceSetting* setting = FindAnimationSourceSetting(clipName);
                if (sourcePath.empty())
                {
                    m_animationSourceSettings.erase(
                        std::remove_if(
                            m_animationSourceSettings.begin(),
                            m_animationSourceSettings.end(),
                            [&clipName](const AnimationSourceSetting& _candidate)
                            {
                                return _candidate.m_clipName == clipName;
                            }),
                        m_animationSourceSettings.end());
                }
                else if (setting != nullptr)
                {
                    setting->m_sourcePath = sourcePath;
                    m_animationSourcesDirty = true;
                    if (m_autoApplyAnimationSources)
                    {
                        (void)ApplyAnimationSource(_renderer, clipName, sourcePath);
                    }
                }
                else
                {
                    m_animationSourceSettings.push_back({ clipName, sourcePath });
                    m_animationSourcesDirty = true;
                    if (m_autoApplyAnimationSources)
                    {
                        (void)ApplyAnimationSource(_renderer, clipName, sourcePath);
                    }
                }
            }
            if (ImGui::BeginCombo("候補##AnimationSourceCandidate", "候補"))
            {
                for (const std::string& candidate : m_animationCandidates)
                {
                    if (m_animationCandidateFilter[0] != '\0'
                        && ResourcePaths::NormalizeKey(candidate).find(ResourcePaths::NormalizeKey(m_animationCandidateFilter.data())) == std::string::npos)
                    {
                        continue;
                    }
                    const bool isSelected = std::string(sourceBuffer.data()) == candidate;
                    if (ImGui::Selectable(candidate.c_str(), isSelected))
                    {
                        strncpy_s(sourceBuffer.data(), sourceBuffer.size(), candidate.c_str(), _TRUNCATE);
                        AnimationSourceSetting* setting = FindAnimationSourceSetting(clipName);
                        if (setting != nullptr)
                        {
                            setting->m_sourcePath = candidate;
                        }
                        else
                        {
                            m_animationSourceSettings.push_back({ clipName, candidate });
                        }
                        m_animationSourcesDirty = true;
                        if (m_autoApplyAnimationSources)
                        {
                            (void)ApplyAnimationSource(_renderer, clipName, candidate);
                        }
                    }
                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }

            const std::string sourcePath = sourceBuffer.data();
            ImGui::TableSetColumnIndex(2);
            if (sourcePath.empty())
            {
                ImGui::TextDisabled("未指定（自動）");
            }
            else
            {
                const std::filesystem::path resolvedPath = DataPathResolver::Resolve(sourcePath);
                std::error_code errorCode;
                const bool isRegularFile = std::filesystem::is_regular_file(resolvedPath, errorCode);
                const bool isAvailable = isRegularFile && !errorCode;
                if (isAvailable)
                {
                    ImGui::TextColored(ImVec4(0.25f, 1.0f, 0.35f, 1.0f), "ファイルあり");
                }
                else
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f), "ファイルなし");
                }
            }

            ImGui::TableSetColumnIndex(3);
            if (ImGui::Button("適用##ApplyAnimationSource"))
            {
                if (sourcePath.empty())
                {
                    m_sourceStatus = "アニメーションファイルが指定されていません。";
                }
                else if (ApplyAnimationSource(_renderer, clipName, sourcePath))
                {
                    m_sourceStatus = "アニメーションファイルを適用しました: " + clipName;
                }
                else
                {
                    m_sourceStatus = "アニメーションファイルの適用に失敗しました: " + sourcePath;
                }
            }
            if (ImGui::Button("既定へ戻す##ResetAnimationSource"))
            {
                m_animationSourceSettings.erase(
                    std::remove_if(
                        m_animationSourceSettings.begin(),
                        m_animationSourceSettings.end(),
                        [&clipName](const AnimationSourceSetting& _candidate)
                        {
                            return _candidate.m_clipName == clipName;
                        }),
                    m_animationSourceSettings.end());
                m_sourceStatus = "指定を解除しました。次回モデル読み込みから既定値を使用します。";
                m_animationSourcesDirty = true;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (ImGui::Button("指定を一括適用##ApplyAllAnimationSources"))
    {
        bool isApplied = true;
        for (const AnimationSourceSetting& setting : m_animationSourceSettings)
        {
            // 一件の失敗で後続クリップの適用を打ち切らず、全体の成否だけを記録します。
            if (!ApplyAnimationSource(_renderer, setting.m_clipName, setting.m_sourcePath))
            {
                isApplied = false;
            }
        }
        if (isApplied)
        {
            m_sourceStatus = "アニメーションファイル指定を一括適用しました。";
        }
        else
        {
            m_sourceStatus = "一部のアニメーションファイルを適用できませんでした。";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("アニメーション指定を保存##SaveAnimationSources"))
    {
        SaveAnimationSources();
    }
    ImGui::SameLine();
    if (ImGui::Button("保存済みへ戻す##ResetAnimationSources"))
    {
        LoadAnimationSources();
        m_sourceStatus = "保存済みのアニメーションファイル指定へ戻しました。";
    }
    ImGui::TextUnformatted(
        "指定を保存すると、次回このモデルを読み込んだときとゲーム起動時にも使用されます。");
}

// カタログにあるクリップの読み込み状態と追加操作を描画する関数
void AnimationEditorSystem::DrawClipCatalog(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    ImGui::InputText("クリップを検索##ClipFilter", m_clipFilter.data(), m_clipFilter.size());
    if (ImGui::BeginTable(
            "AnimationClipCatalog",
            5,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
    {
        ImGui::TableSetupColumn("クリップ");
        ImGui::TableSetupColumn("状態");
        ImGui::TableSetupColumn("チャンネル数");
        ImGui::TableSetupColumn("武器表示");
        ImGui::TableSetupColumn("武器モデル");
        ImGui::TableHeadersRow();
        const std::vector<std::string>& clipCatalog = GetClipCatalog(_model);
        std::string currentClipName;
        if (_renderer.Skin() != nullptr)
        {
            currentClipName = _renderer.Skin()->GetCurrentClipName();
        }
        for (const std::string& clipNameString : clipCatalog)
        {
            if (m_clipFilter[0] != '\0'
                && NormalizeClipName(clipNameString).find(NormalizeClipName(m_clipFilter.data())) == std::string::npos)
            {
                continue;
            }
            const bool isLoaded = _model.FindClip(clipNameString) != nullptr;
            ClipAttachmentSetting* setting = FindClipAttachmentSetting(
                m_clipAttachmentSettings, clipNameString);
            ImGui::PushID(clipNameString.c_str());
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(clipNameString.c_str());
            ImGui::TableSetColumnIndex(1);
            if (isLoaded)
            {
                ImGui::TextColored(ImVec4(0.25f, 1.0f, 0.35f, 1.0f), "読み込み済み");
            }
            else
            {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f), "未読み込み");
            }
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%zu", _model.GetClipChannelCount(clipNameString));
            ImGui::TableSetColumnIndex(3);
            if (setting != nullptr)
            {
                const bool isVisibilityChanged = ImGui::Checkbox(
                    "##ClipWeaponVisible", &setting->m_isVisible);
                if (isVisibilityChanged && currentClipName == clipNameString)
                {
                    m_appliedClipAttachmentClip.clear();
                }
                if (ImGui::Button("削除##RemoveClipAttachment"))
                {
                    m_clipAttachmentSettings.erase(
                        std::remove_if(
                            m_clipAttachmentSettings.begin(),
                            m_clipAttachmentSettings.end(),
                            [&setting](const ClipAttachmentSetting& _candidate)
                            {
                                return &_candidate == setting;
                            }),
                        m_clipAttachmentSettings.end());
                    if (currentClipName == clipNameString)
                    {
                        m_appliedClipAttachmentClip.clear();
                    }
                    setting = nullptr;
                }
            }
            else
            {
                const bool fallbackVisible =
                    PlayerAnimationResolver::IsWeaponVisibleClip(clipNameString);
                if (fallbackVisible)
                {
                    ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.55f, 1.0f), "表示");
                }
                else
                {
                    ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.55f, 1.0f), "非表示");
                }
                if (ImGui::Button("＋##AddClipAttachment"))
                {
                    m_clipAttachmentSettings.push_back({
                        clipNameString, fallbackVisible, {} });
                    if (currentClipName == clipNameString)
                    {
                        m_appliedClipAttachmentClip.clear();
                    }
                }
            }
            ImGui::TableSetColumnIndex(4);
            if (setting != nullptr)
            {
                const char* currentModel = "(既定)";
                if (!setting->m_attachmentModelPath.empty())
                {
                    currentModel = setting->m_attachmentModelPath.c_str();
                }
                if (ImGui::BeginCombo("##ClipAttachmentModel", currentModel))
                {
                    const bool isDefaultSelected = setting->m_attachmentModelPath.empty();
                    if (ImGui::Selectable("(既定)", isDefaultSelected))
                    {
                        setting->m_attachmentModelPath.clear();
                        if (currentClipName == clipNameString)
                        {
                            m_appliedClipAttachmentClip.clear();
                        }
                    }
                    if (isDefaultSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                    for (const std::string& candidate : m_attachmentModelCandidates)
                    {
                        const bool isSelected = setting->m_attachmentModelPath == candidate;
                        if (ImGui::Selectable(candidate.c_str(), isSelected))
                        {
                            setting->m_attachmentModelPath = candidate;
                            if (currentClipName == clipNameString)
                            {
                                m_appliedClipAttachmentClip.clear();
                            }
                        }
                        if (isSelected)
                        {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            else
            {
                ImGui::TextDisabled("(既定)");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (ImGui::Checkbox(
            "クリップ設定をプレビューへ適用##ApplyClipAttachment",
            &m_isApplyingClipAttachment))
    {
        m_appliedClipAttachmentClip.clear();
    }
    ImGui::SameLine();
    ImGui::TextUnformatted("対象アタッチメント: Weapon");
    if (ImGui::Button("クリップ別武器設定を保存##SaveClipAttachment"))
    {
        SaveClipAttachments();
    }
    ImGui::SameLine();
    if (ImGui::Button("リセット##ResetClipAttachment"))
    {
        LoadClipAttachments();
    }

    ImGui::InputText("クリップソースパス##ClipSourcePath", m_clipSourcePath.data(), m_clipSourcePath.size());
    ImGui::InputText("クリップ名##ClipName", m_clipName.data(), m_clipName.size());
    ImGui::TextUnformatted("登録後はアニメーション指定を保存してください。");
    if (m_animationSourcesDirty)
    {
        ImGui::TextUnformatted("* アニメーション指定に未保存の変更があります");
    }
    if (ImGui::Button("クリップを登録##AddClip"))
    {
        const std::string sourcePath = m_clipSourcePath.data();
        const std::string clipName = m_clipName.data();
        if (sourcePath.empty() || clipName.empty())
        {
            m_sourceStatus = "クリップのソースパスと名前は必須です。";
        }
        else if (clipName.find('|') != std::string::npos)
        {
            m_sourceStatus = "クリップ名に | は使用できません。";
        }
        else if (!ApplyAnimationSource(_renderer, clipName, sourcePath))
        {
            m_sourceStatus = "アニメーションを読み込めません。ファイルの存在とアニメーションデータを確認してください: " + sourcePath;
        }
        else
        {
            // ModelはModelCacheで共有されるため、追加クリップは同じModelを使う他のインスタンスにも反映されます。
            if (auto* setting = FindAnimationSourceSetting(clipName))
            {
                setting->m_sourcePath = sourcePath;
            }
            else
            {
                m_animationSourceSettings.push_back({ clipName, sourcePath });
            }
            m_animationSourcesDirty = true;
            const auto& clipNames = _model.GetClipNames();
            m_selectedClipIndex = 0;
            if (!clipNames.empty())
            {
                m_selectedClipIndex = static_cast<int>(clipNames.size() - 1);
            }
            m_crossfadeClipIndex = m_selectedClipIndex;
            if (clipNames.empty())
            {
                m_sourceStatus = "クリップを追加しました。";
            }
            else
            {
                m_sourceStatus = "クリップを追加しました: " + clipNames.back();
            }
        }
    }

    ImGui::SameLine();
    if (ImGui::Button("兄弟ファイルとして導入##InstallSiblingClip"))
    {
        InstallSelectedClip(_renderer, _model);
    }

    if (!m_pendingInstallDestination.empty())
    {
        ImGui::Text(
            "保存先が存在します。上書きを確認してください: %s",
            m_pendingInstallDestination.string().c_str());
        if (ImGui::Button("上書きを確認##InstallClip"))
        {
            std::error_code errorCode;
            const bool copied = std::filesystem::copy_file(
                m_pendingInstallSource,
                m_pendingInstallDestination,
                std::filesystem::copy_options::overwrite_existing,
                errorCode);
            if (copied && !errorCode)
            {
                m_sourceStatus = "兄弟クリップを上書きしました。";
            }
            else
            {
                m_sourceStatus = "兄弟クリップの導入に失敗しました。";
            }
            if (copied && !errorCode && m_selectedClipIndex >= 0)
            {
                GameObject* object = GetPreviewObject();
                ModelRendererComponent* renderer = nullptr;
                if (object != nullptr)
                {
                    renderer = object->GetComponent<ModelRendererComponent>();
                }
                Model* model = nullptr;
                if (renderer != nullptr && renderer->GetModel() != nullptr)
                {
                    model = renderer->GetModel().get();
                }
                if (model != nullptr && static_cast<std::size_t>(m_selectedClipIndex) < model->GetClipNames().size())
                {
                    const std::string clipName = model->GetClipNames()[static_cast<std::size_t>(m_selectedClipIndex)];
                    if (FindAnimationSourceSetting(clipName) == nullptr)
                    {
                        m_animationSourceSettings.push_back({ clipName, m_pendingInstallSource.generic_string() });
                    }
                    m_animationSourcesDirty = true;
                }
            }
            m_pendingInstallSource.clear();
            m_pendingInstallDestination.clear();
        }
        ImGui::SameLine();
        if (ImGui::Button("キャンセル##InstallClip"))
        {
            m_pendingInstallSource.clear();
            m_pendingInstallDestination.clear();
            m_sourceStatus = "兄弟クリップの導入をキャンセルしました。";
        }
    }
}

// 編集中のアニメーションソース指定をストアへ保存する関数
void AnimationEditorSystem::SaveAnimationSources()
{
    GameObject* object = GetPreviewObject();
    ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    Model* model = nullptr;
    if (renderer != nullptr && renderer->GetModel() != nullptr)
    {
        model = renderer->GetModel().get();
    }
    if (renderer == nullptr || model == nullptr)
    {
        m_sourceStatus = "プレビュー中のモデルを利用できません。";
        return;
    }

    AnimationSourceStore store(m_animationSourceFilePath);
    for (const std::string& clipName : GetClipCatalog(*model))
    {
        const AnimationSourceSetting* setting = FindAnimationSourceSetting(clipName);
        if (setting != nullptr && !setting->m_sourcePath.empty())
        {
            store.Upsert(m_modelPath, *setting);
        }
        else
        {
            store.Remove(m_modelPath, clipName);
        }
    }
    const bool saved = store.Save();
    if (saved)
    {
        m_animationSourcesDirty = false;
        m_savedEditState[3] = GetEditState()[3];
        (void)SaveCurrentModelSelection();
    }
    if (saved)
    {
        m_sourceStatus = "アニメーションファイル指定を保存しました。";
    }
    else
    {
        m_sourceStatus = "Data/Models/AnimationClipSource.json の保存に失敗しました。書き込み権限と空き容量を確認してください。";
    }
}

// 保存済みのアニメーションソース指定を再読み込みする関数
void AnimationEditorSystem::LoadAnimationSources()
{
    m_animationSourceSettings.clear();

    GameObject* object = GetPreviewObject();
    ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    Model* model = nullptr;
    if (renderer != nullptr && renderer->GetModel() != nullptr)
    {
        model = renderer->GetModel().get();
    }
    if (renderer == nullptr || model == nullptr)
    {
        return;
    }

    AnimationSourceStore store(m_animationSourceFilePath);
    m_animationSourceSettings = store.CollectByModel(m_modelPath);
    m_animationSourcesDirty = false;
    m_savedEditState = GetEditState();
}

// クリップ名に対応する編集中のアニメーションソース指定を検索する関数
AnimationSourceSetting* AnimationEditorSystem::FindAnimationSourceSetting(
    const std::string& _clipName)
{
    const auto found = std::find_if(
        m_animationSourceSettings.begin(),
        m_animationSourceSettings.end(),
        [&_clipName](const AnimationSourceSetting& _setting)
        {
            return _setting.m_clipName == _clipName;
        });
    if (found == m_animationSourceSettings.end())
    {
        return nullptr;
    }
    return &*found;
}

// 指定ファイルをクリップへ読み込み、同名の既存クリップを置き換える関数
bool AnimationEditorSystem::ApplyAnimationSource(
    ModelRendererComponent& _renderer,
    const std::string& _clipName,
    const std::string& _sourcePath)
{
    if (_clipName.empty() || _sourcePath.empty())
    {
        return false;
    }

    const std::filesystem::path resolvedPath = DataPathResolver::Resolve(_sourcePath);
    std::error_code errorCode;
    const bool isRegularFile = std::filesystem::is_regular_file(resolvedPath, errorCode);
    if (!isRegularFile || errorCode)
    {
        return false;
    }
    return _renderer.LoadAnimation(_sourcePath, _clipName, true, true);
}

// 編集中のクリップ別武器表示設定をストアへ保存する関数
bool AnimationEditorSystem::SaveClipAttachments()
{
    GameObject* object = GetPreviewObject();
    ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    Model* model = nullptr;
    if (renderer != nullptr && renderer->GetModel() != nullptr)
    {
        model = renderer->GetModel().get();
    }
    if (renderer == nullptr || model == nullptr)
    {
        m_clipStatus = "プレビュー中のモデルを利用できません。";
        return false;
    }

    const ModelRendererComponent::Attachment* attachment =
        renderer->FindAttachment("Weapon");
    if (attachment == nullptr)
    {
        m_clipStatus = "武器アタッチメントを利用できません。";
        return false;
    }

    for (const ClipAttachmentSetting& setting : m_clipAttachmentSettings)
    {
        if (setting.m_clipName.empty() || setting.m_clipName.find('|') != std::string::npos
            || (setting.m_hasPoseOverride && !AttachmentOffsetStore::IsValidPose(setting.m_pose)))
        {
            m_clipStatus = "クリップ別武器設定に保存できない名前または姿勢が含まれています。";
            return false;
        }
    }

    ClipAttachmentStore store(m_clipAttachmentFilePath);
    const std::vector<std::string>& clipCatalog = GetClipCatalog(*model);
    for (const std::string& clipName : clipCatalog)
    {
        const ClipAttachmentSetting* setting = FindClipAttachmentSetting(
            m_clipAttachmentSettings, clipName);
        if (setting != nullptr)
        {
            store.Upsert(m_modelPath, "Weapon", *setting);
        }
        else
        {
            store.Remove(m_modelPath, "Weapon", clipName);
        }
    }
    const bool saved = store.Save();
    if (saved)
    {
        m_savedEditState[2] = GetEditState()[2];
        (void)SaveCurrentModelSelection();
    }
    if (saved)
    {
        m_clipStatus = "クリップ別武器設定を保存しました。";
    }
    else
    {
        m_clipStatus = "クリップ別武器設定の保存に失敗しました。";
    }
    return saved;
}

// 保存済みのクリップ別武器表示設定を再読み込みする関数
void AnimationEditorSystem::LoadClipAttachments()
{
    m_clipAttachmentSettings.clear();
    m_defaultAttachmentModelPath.clear();

    GameObject* object = GetPreviewObject();
    ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    Model* model = nullptr;
    if (renderer != nullptr && renderer->GetModel() != nullptr)
    {
        model = renderer->GetModel().get();
    }
    if (renderer == nullptr || model == nullptr)
    {
        m_appliedClipAttachmentClip.clear();
        return;
    }

    const ModelRendererComponent::Attachment* attachment =
        renderer->FindAttachment("Weapon");
    if (attachment != nullptr)
    {
        AttachmentOffsetStore offsetStore(m_attachmentOffsetFilePath);
        if (const AttachmentOffset* stored = offsetStore.Find(m_modelPath, "Weapon"))
        {
            m_defaultWeaponPose = *stored;
        }
        else
        {
            m_defaultWeaponPose.m_socketBoneName = "mixamorig:RightHand";
            m_defaultWeaponPose.m_positionOffset = Vector3{};
            m_defaultWeaponPose.m_rotationEulerDegrees = Vector3{};
            m_defaultWeaponPose.m_uniformScale = 1.0f;
            m_defaultWeaponPose.m_attachmentModelPath = DEFAULT_WEAPON_MODEL_PATH;
            m_defaultWeaponPose.m_isInheritingBodyScale = true;
        }
        if (!m_defaultWeaponPose.m_attachmentModelPath.empty())
        {
            m_defaultAttachmentModelPath = m_defaultWeaponPose.m_attachmentModelPath;
        }
        else
        {
            m_defaultAttachmentModelPath = DEFAULT_WEAPON_MODEL_PATH;
        }
    }

    ClipAttachmentStore store(m_clipAttachmentFilePath);
    for (const std::string& clipName : GetClipCatalog(*model))
    {
        if (const ClipAttachmentSetting* stored = store.Find(
                m_modelPath, "Weapon", clipName))
        {
            m_clipAttachmentSettings.push_back(*stored);
        }
    }
    m_appliedClipAttachmentClip.clear();
}

// 再生中クリップに対応する武器表示設定をプレビューへ適用する関数
void AnimationEditorSystem::ApplyClipAttachmentToPreview(
    ModelRendererComponent& _renderer)
{
    if (!m_isApplyingClipAttachment || m_isGizmoDragging || ImGui::IsAnyItemActive())
    {
        return;
    }

    ModelRendererComponent::Attachment* attachment =
        _renderer.FindAttachment("Weapon");
    SkinnedModelInstance* skin = _renderer.Skin();
    if (attachment == nullptr || skin == nullptr)
    {
        return;
    }

    const std::string& currentClipName = skin->GetCurrentClipName();
    if (currentClipName.empty()
        || currentClipName == m_appliedClipAttachmentClip)
    {
        return;
    }

    const ClipAttachmentSetting* setting = FindClipAttachmentSetting(
        m_clipAttachmentSettings, currentClipName);
    const ClipAttachmentResolver::ClipAttachmentDecision decision =
        ClipAttachmentResolver::Resolve(
            setting,
            PlayerAnimationResolver::IsWeaponVisibleClip(currentClipName),
            m_defaultAttachmentModelPath,
            m_defaultWeaponPose);
    _renderer.ApplyAttachmentPose("Weapon", decision.m_pose);
    _renderer.SetAttachmentVisible("Weapon", decision.m_isVisible);
    if (decision.m_isVisible
        && !decision.m_modelPath.empty()
        && attachment->m_modelPath != decision.m_modelPath)
    {
        _renderer.SetAttachmentModel("Weapon", decision.m_modelPath);
    }
    attachment->m_leftPalmContact = setting && attachment->m_modelPath == decision.m_modelPath
        ? setting->m_leftPalmContact : std::nullopt;
    m_hasWeaponUndo = false;
    m_appliedClipAttachmentClip = currentClipName;
}

// 選択中クリップを兄弟ファイル規約で導入する関数
void AnimationEditorSystem::InstallSelectedClip(
    ModelRendererComponent& _renderer,
    Model& _model)
{
    const auto& clipNames = _model.GetClipNames();
    if (clipNames.empty()
        || m_selectedClipIndex < 0
        || static_cast<std::size_t>(m_selectedClipIndex) >= clipNames.size())
    {
        m_sourceStatus = "クリップが選択されていません。";
        return;
    }

    const std::filesystem::path sourcePath =
        DataPathResolver::Resolve(std::filesystem::path(m_clipSourcePath.data()));
    if (sourcePath.empty() || !std::filesystem::exists(sourcePath))
    {
        m_sourceStatus = "クリップのソースファイルが存在しません。";
        return;
    }

    const std::filesystem::path modelPath =
        DataPathResolver::Resolve(std::filesystem::path(_renderer.GetSourcePath()));
    const std::filesystem::path destinationPath = modelPath.parent_path()
        / (modelPath.stem().string() + "_" + clipNames[static_cast<std::size_t>(m_selectedClipIndex)]
            + modelPath.extension().string());
    std::error_code errorCode;
    if (std::filesystem::exists(destinationPath, errorCode))
    {
        m_pendingInstallSource = sourcePath;
        m_pendingInstallDestination = destinationPath;
        m_sourceStatus = "コピー前に上書きを確認してください。";
        return;
    }
    bool isCopied = false;
    if (!errorCode)
    {
        isCopied = std::filesystem::copy_file(
            sourcePath,
            destinationPath,
            std::filesystem::copy_options::none,
            errorCode);
    }
    if (!isCopied || errorCode)
    {
        m_sourceStatus = "兄弟クリップの導入に失敗しました。";
        return;
    }
    m_sourceStatus = "兄弟クリップを導入しました。";
    if (m_selectedClipIndex >= 0 && static_cast<std::size_t>(m_selectedClipIndex) < clipNames.size()
        && FindAnimationSourceSetting(clipNames[static_cast<std::size_t>(m_selectedClipIndex)]) == nullptr)
    {
        m_animationSourceSettings.push_back({ clipNames[static_cast<std::size_t>(m_selectedClipIndex)], sourcePath.generic_string() });
        m_animationSourcesDirty = true;
    }
}
