#include "ModelRendererComponent.h"

#include <algorithm>
#include <filesystem>
#include <unordered_map>

#include "02-Debug/Logger.h"
#include "03-Math/RotationMath.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/AnimationSourceStore.h"
#include "10-Resource/AttachmentOffsetStore.h"
#include "10-Resource/BoneCorrectionStore.h"
#include "10-Resource/ModelCache.h"
#include "10-Resource/ModelPresentationStore.h"
#include "13-Render/Core/Model.h"
#include "13-Render/Core/ModelShader.h"
#include "13-Render/Core/SkinnedModelInstance.h"

namespace
{
    /**
     * @brief 静的アタッチメントをノード変換ベイク付きで読み込みます。
     * @param[in] _modelPath 読み込むアタッチメントモデルの入力パスです。
     * @return 読み込んだModel、失敗時はnullptrです。
     */
    std::shared_ptr<Model> LoadAttachmentModel(const std::string& _modelPath)
    {
        ModelCache::LoadParams params{ 1.0f, true, false, true };
        std::shared_ptr<Model> model =
            ModelCache::GetOrLoad(DataPathResolver::Resolve(_modelPath), params);
        if (model && model->HasSkin())
        {
            Logger::Warning(
                "[ModelRendererComponent] Skinned attachment detected; retrying without "
                "vertex transform bake. Path = " + _modelPath);
            params.m_preTransformVertices = false;
            model = ModelCache::GetOrLoad(
                DataPathResolver::Resolve(_modelPath), params);
        }
        return model;
    }
}

// ModelRendererComponentを生成する関数
/** @brief 現在の姿勢をコピーします。 @param[in] _key 識別名です。 @return 現在の姿勢です。 */
AttachmentOffset ModelRendererComponent::GetAttachmentPose(const std::string& _key) const
{
    AttachmentOffset pose;
    if (const auto* attachment = FindAttachment(_key))
    {
        pose.m_socketBoneName = attachment->m_socketBoneName;
        pose.m_positionOffset = attachment->m_positionOffset;
        pose.m_rotationEulerDegrees = attachment->m_rotationEulerDegrees;
        pose.m_uniformScale = attachment->m_uniformScale;
        pose.m_isInheritingBodyScale = attachment->m_isInheritingBodyScale;
        pose.m_attachmentModelPath = attachment->m_modelPath;
    }
    return pose;
}

/** @brief 姿勢を反映してソケットを解決します。 @param[in] _key 識別名です。 @param[in] _pose 適用姿勢です。 */
void ModelRendererComponent::ApplyAttachmentPose(const std::string& _key, const AttachmentOffset& _pose)
{
    if (auto* attachment = FindAttachment(_key))
    {
        attachment->m_socketBoneName = _pose.m_socketBoneName;
        if (m_model)
        {
            attachment->m_socketBoneIndex = m_model->FindBoneIndex(_pose.m_socketBoneName);
        }
        else
        {
            attachment->m_socketBoneIndex = -1;
        }
        attachment->m_positionOffset = _pose.m_positionOffset;
        attachment->m_rotationEulerDegrees = _pose.m_rotationEulerDegrees;
        attachment->m_uniformScale = _pose.m_uniformScale;
        attachment->m_isInheritingBodyScale = _pose.m_isInheritingBodyScale;
    }
}

// ModelRendererComponentを生成する関数
ModelRendererComponent::ModelRendererComponent() = default;

// ModelRendererComponentとper-instanceスキン状態を破棄する関数
ModelRendererComponent::~ModelRendererComponent() = default;

// モデルファイルを読み込む関数
bool ModelRendererComponent::Load(
    const std::string& _filePath,
    float _scale,
    bool _flip,
    bool _simple,
    bool _autoPlayFirstClip,
    std::span<const std::string_view> _siblingClipNames,
    std::function<void()> _onProgress)
{
    const ModelCache::LoadParams params{ _scale, _flip, _simple };
    if (_onProgress)
    {
        _onProgress();
    }
    const auto loadedModel = ModelCache::GetOrLoad(DataPathResolver::Resolve(_filePath), params, _onProgress);
    if (_onProgress)
    {
        _onProgress();
    }
    if (!loadedModel)
    {
        Logger::Error("[ModelRendererComponent] Failed to load model. Path = " + _filePath);
        return false;
    }

    // 読み込みに失敗した場合は、編集中のモデルとアタッチメントを維持します。
    m_model = loadedModel;
    m_sourcePath = _filePath;
    m_autoPlayFirstClip = _autoPlayFirstClip;
    m_isAnimationPlaying = true;
    SetModel(m_model);
    (void)LoadSiblingAnimationClips(_siblingClipNames, _onProgress);
    if (m_autoPlayFirstClip && m_skin)
    {
        const std::string initialClip = ResolveInitialClip(m_model->GetClipNames());
        if (!initialClip.empty())
        {
            (void)m_skin->PlayClip(initialClip, true);
        }
    }
    return true;
}

// 本体モデルと同じ場所にある指定クリップを規約名で追加する関数
bool ModelRendererComponent::LoadSiblingAnimationClips(
    std::span<const std::string_view> _clipNames,
    std::function<void()> _onProgress)
{
    if (!m_model || !m_model->HasSkin() || m_sourcePath.empty())
    {
        return false;
    }

    const std::filesystem::path resolvedModelPath = DataPathResolver::Resolve(m_sourcePath);
    AnimationSourceStore animationSourceStore;
    bool loadedAny = false;
    // JSONの任意クリップを先に復元し、失敗した指定は規約ファイルで補います。
    std::vector<std::string> fallbackNames;
    for (const auto& source : animationSourceStore.CollectByModel(m_sourcePath))
    {
        if (_onProgress)
        {
            _onProgress();
        }
        const auto path = DataPathResolver::Resolve(source.m_sourcePath);
        std::error_code error;
        bool isAnimationLoaded = std::filesystem::exists(path, error);
        if (isAnimationLoaded)
        {
            isAnimationLoaded = m_model->EnsureAnimationLoaded(path.string().c_str(), source.m_clipName.c_str(), true);
        }
        if (isAnimationLoaded)
        {
            loadedAny = true;
        }
        else
        {
            Logger::Warning("[ModelRendererComponent] Failed configured animation; trying sibling. Path = "
                + source.m_sourcePath + ", Clip = " + source.m_clipName);
            fallbackNames.push_back(source.m_clipName);
        }
        if (_onProgress)
        {
            _onProgress();
        }
    }
    for (const auto clipName : _clipNames)
    {
        if (!animationSourceStore.Find(m_sourcePath, std::string(clipName)))
        {
            fallbackNames.emplace_back(clipName);
        }
    }
    for (const auto& clipNameString : fallbackNames)
    {
        if (_onProgress)
        {
            _onProgress();
        }
        if (m_model->FindClip(clipNameString) != nullptr)
        {
            if (_onProgress)
            {
                _onProgress();
            }
            continue;
        }
        const std::filesystem::path animationPath = resolvedModelPath.parent_path()
            / (resolvedModelPath.stem().string() + '_' + clipNameString
                + resolvedModelPath.extension().string());
        if (std::filesystem::exists(animationPath))
        {
            // 以前に成功していても、このクリップの読み込みは必ず実行します。
            const bool loaded = m_model->LoadAnimation(
                animationPath.string().c_str(), clipNameString.c_str(), true);
            if (loaded)
            {
                loadedAny = true;
            }
        }
        if (_onProgress)
        {
            _onProgress();
        }
    }
    return loadedAny;
}

// 読み込み済みのモデルと付属モデルを共有し、個別のスキン状態を作る関数
bool ModelRendererComponent::ShareLoadedResources(const ModelRendererComponent& _source)
{
    if (!_source.m_model)
    {
        return false;
    }
    if (this == &_source)
    {
        return true;
    }

    m_sourcePath = _source.m_sourcePath;
    m_model = _source.m_model;
    m_presentation = _source.m_presentation;
    m_attachments = _source.m_attachments;
    m_autoPlayFirstClip = _source.m_autoPlayFirstClip;
    m_isAnimationPlaying = true;
    m_skin.reset();
    if (m_model->HasSkin())
    {
        m_skin = std::make_unique<SkinnedModelInstance>(m_model);
        if (_source.m_skin)
        {
            std::unordered_map<std::string, BoneCorrection> corrections;
            const auto& bones = m_model->GetSkeleton();
            for (std::size_t index = 0; index < bones.size(); ++index)
            {
                if (bones[index].m_hasVertexWeight)
                {
                    corrections.emplace(bones[index].m_name, _source.m_skin->GetBoneCorrection(index));
                }
            }
            m_skin->SetBoneCorrections(corrections);
        }
        if (m_autoPlayFirstClip)
        {
            const std::string initialClip = ResolveInitialClip(m_model->GetClipNames());
            if (!initialClip.empty())
            {
                (void)m_skin->PlayClip(initialClip, true);
            }
        }
    }
    return true;
}

// 追加アニメーションを共有Modelへ読み込む関数
bool ModelRendererComponent::LoadAnimation(
    const std::string& _filePath,
    const std::string& _name,
    bool _flip,
    bool _replaceExisting)
{
    const std::string resolvedPath = DataPathResolver::Resolve(_filePath).string();
    if (!m_model)
    {
        return false;
    }
    if (!m_model->LoadAnimation(
            resolvedPath.c_str(),
            _name.c_str(),
            _flip,
            _replaceExisting))
    {
        return false;
    }
    if (m_model->HasSkin() && !m_skin)
    {
        m_skin = std::make_unique<SkinnedModelInstance>(m_model);
        LoadBoneCorrections();
    }
    return true;
}

// 指定開始時刻からクリップを即時再生する関数
bool ModelRendererComponent::PlayClip(
    const std::string& _name,
    bool _loop,
    double _startTimeSeconds,
    float _clipSpeed)
{
    if (!m_skin)
    {
        return false;
    }
    return m_skin->PlayClip(_name, _loop, _startTimeSeconds, _clipSpeed);
}

// クリップをクロスフェードする関数
bool ModelRendererComponent::CrossFadeTo(
    const std::string& _name,
    bool _loop,
    float _seconds,
    double _startTimeSeconds,
    float _clipSpeed)
{
    if (!m_skin)
    {
        return false;
    }
    return m_skin->CrossFadeTo(_name, _loop, _seconds, _startTimeSeconds, _clipSpeed);
}

// 1体分のアニメーションを進める関数
void ModelRendererComponent::AdvanceAnimation(float _deltaTime)
{
    if (m_isAnimationPlaying && m_skin)
    {
        m_skin->Update(_deltaTime);
        // 銃の向きを確定してから、同じ姿勢の接点に左手を合わせます。
        for (auto& [key, attachment] : m_attachments)
        {
            auto& aim = attachment.m_aim;
            if (aim) aim->m_skeletonPose.reset();
            if (!aim && !attachment.m_leftPalmContact) continue;
            DirectX::SimpleMath::Matrix toSkeleton;
            DirectX::XMMATRIX socketPose;
            if (!TryMakeAttachmentWorldMatrix(attachment, DirectX::XMMatrixIdentity(), socketPose)) continue;
            toSkeleton = socketPose;
            DirectX::XMMATRIX world;
            if (aim && aim->m_worldDirection.LengthSquared() > 0.0f && MakeWorldMatrix(world))
            {
                using DirectX::SimpleMath::Matrix;
                const Matrix skeletonWorld = ModelPresentationMath::MakeMatrix(m_presentation, m_model->GetScaleBase()) * world;
                if (skeletonWorld.Determinant() != 0.0f)
                {
                    const Vector3 target = Vector3::TransformNormal(aim->m_worldDirection, skeletonWorld.Invert());
                    const Vector3 forward = Vector3::TransformNormal(aim->m_localForward, toSkeleton);
                    const Vector3 pivot = Vector3::Transform(aim->m_localPivot, toSkeleton);
                    toSkeleton *= Matrix::CreateTranslation(-pivot) * RotationMath::RotateBetween(forward, target)
                        * Matrix::CreateTranslation(pivot);
                    aim->m_skeletonPose = toSkeleton;
                }
            }
            if (attachment.m_leftPalmContact)
            {
                Vector3 target;
                DirectX::XMStoreFloat3(&target, DirectX::XMVector3TransformCoord(
                    DirectX::XMLoadFloat3(&*attachment.m_leftPalmContact), toSkeleton));
                m_skin->PlaceLeftPalm(target);
            }
        }
    }
}

// アニメーション更新の一時停止状態を設定する関数
void ModelRendererComponent::SetAnimationPlaying(bool _isPlaying)
{
    m_isAnimationPlaying = _isPlaying;
}

// アニメーション更新が有効か確認する関数
bool ModelRendererComponent::IsAnimationPlaying() const
{
    return m_isAnimationPlaying;
}

// スキンモデルか確認する関数
bool ModelRendererComponent::IsSkinned() const
{
    return m_skin != nullptr;
}

// スキンインスタンスを取得する関数
SkinnedModelInstance* ModelRendererComponent::Skin()
{
    return m_skin.get();
}

// スキンインスタンスを読み取り専用で取得する関数
const SkinnedModelInstance* ModelRendererComponent::Skin() const
{
    return m_skin.get();
}

// 読み込み済みModelを設定する関数
void ModelRendererComponent::SetModel(const std::shared_ptr<Model>& _model)
{
    m_model = _model;
    m_skin.reset();
    m_presentation = ModelPresentation{};
    if (!m_sourcePath.empty())
    {
        ModelPresentationStore store;
        if (const ModelPresentation* stored = store.Find(m_sourcePath))
        {
            m_presentation = *stored;
        }
    }
    if (m_model && m_model->HasSkin())
    {
        m_skin = std::make_unique<SkinnedModelInstance>(m_model);
        LoadBoneCorrections();
    }
}

// モデルパスに対応するボーン補正をスキンインスタンスへ読み込む関数
void ModelRendererComponent::LoadBoneCorrections()
{
    if (!m_model || !m_skin)
    {
        return;
    }

    BoneCorrectionStore store;
    std::unordered_map<std::string, BoneCorrection> corrections;
    for (const Model::SkeletonBone& bone : m_model->GetSkeleton())
    {
        if (!bone.m_hasVertexWeight)
        {
            continue;
        }
        if (const BoneCorrection* correction = store.Find(m_sourcePath, bone.m_name))
        {
            corrections.emplace(bone.m_name, *correction);
        }
    }
    m_skin->SetBoneCorrections(corrections);
}

// 初期再生クリップをIdle優先で決定する関数
std::string ModelRendererComponent::ResolveInitialClip(const std::vector<std::string>& _clipNames)
{
    for (const std::string& clipName : _clipNames)
    {
        if (clipName == "Idle")
        {
            return clipName;
        }
    }
    for (const std::string& clipName : _clipNames)
    {
        if (!clipName.empty())
        {
            return clipName;
        }
    }
    return {};
}

// 描画対象のModelを取得する関数
const std::shared_ptr<Model>& ModelRendererComponent::GetModel() const
{
    return m_model;
}

// 読み込み元パスを取得する関数
const std::string& ModelRendererComponent::GetSourcePath() const
{
    return m_sourcePath;
}

// モデル固有の表示補正値を設定する関数
void ModelRendererComponent::SetPresentation(const ModelPresentation& _presentation)
{
    m_presentation = _presentation;
}

// モデル固有の表示補正値を取得する関数
const ModelPresentation& ModelRendererComponent::GetPresentation() const
{
    return m_presentation;
}

// 付属モデルを登録する関数
bool ModelRendererComponent::AddAttachment(
    const std::string& _key,
    const std::string& _modelPath,
    const std::string& _socketBoneName)
{
    if (_key.empty() || _modelPath.empty() || !m_model)
    {
        return false;
    }

    const std::shared_ptr<Model> attachmentModel = LoadAttachmentModel(_modelPath);
    if (!attachmentModel)
    {
        Logger::Warning("[ModelRendererComponent] Attachment model load failed. Path = " + _modelPath);
        return false;
    }

    auto found = std::find_if(
        m_attachments.begin(),
        m_attachments.end(),
        [&_key](const auto& _entry) { return _entry.first == _key; });
    if (found == m_attachments.end())
    {
        found = m_attachments.emplace(m_attachments.end(), _key, Attachment{});
    }

    Attachment& attachment = found->second;
    // 別の本体モデルへ登録し直した際に、以前の位置・回転・倍率を持ち越しません。
    attachment = Attachment{};
    attachment.m_model = attachmentModel;
    attachment.m_modelPath = _modelPath;
    attachment.m_isInheritingBodyScale = true;
    attachment.m_socketBoneName = _socketBoneName;
    attachment.m_socketBoneIndex = m_model->FindBoneIndex(_socketBoneName);

    AttachmentOffsetStore store;
    if (const AttachmentOffset* stored = store.Find(m_sourcePath, _key))
    {
        attachment.m_socketBoneName = stored->m_socketBoneName;
        attachment.m_positionOffset = stored->m_positionOffset;
        attachment.m_rotationEulerDegrees = stored->m_rotationEulerDegrees;
        attachment.m_uniformScale = stored->m_uniformScale;
        attachment.m_isInheritingBodyScale = stored->m_isInheritingBodyScale;
        attachment.m_socketBoneIndex = m_model->FindBoneIndex(attachment.m_socketBoneName);
        if (!stored->m_attachmentModelPath.empty())
        {
            (void)SetAttachmentModel(_key, stored->m_attachmentModelPath);
        }
    }
    return true;
}

// 付属モデルのモデルファイルを差し替える関数
bool ModelRendererComponent::SetAttachmentModel(
    const std::string& _key,
    const std::string& _modelPath)
{
    Attachment* attachment = FindAttachment(_key);
    if (attachment == nullptr || _modelPath.empty())
    {
        return false;
    }

    const std::shared_ptr<Model> replacementModel = LoadAttachmentModel(_modelPath);
    if (!replacementModel)
    {
        Logger::Warning("[ModelRendererComponent] Attachment model load failed. Path = " + _modelPath);
        return false;
    }

    attachment->m_aim.reset();
    attachment->m_model = replacementModel;
    attachment->m_modelPath = _modelPath;
    return true;
}

// 付属モデルの表示可否を設定する関数
void ModelRendererComponent::SetAttachmentVisible(
    const std::string& _key,
    bool _isVisible)
{
    if (Attachment* attachment = FindAttachment(_key))
    {
        attachment->m_isVisible = _isVisible;
    }
}

// 付属モデルの設定を取得する関数
ModelRendererComponent::Attachment* ModelRendererComponent::FindAttachment(
    const std::string& _key)
{
    const auto found = std::find_if(
        m_attachments.begin(),
        m_attachments.end(),
        [&_key](const auto& _entry) { return _entry.first == _key; });
    if (found == m_attachments.end())
    {
        return nullptr;
    }
    return &found->second;
}

// 付属モデルの設定を読み取り専用で取得する関数
const ModelRendererComponent::Attachment* ModelRendererComponent::FindAttachment(
    const std::string& _key) const
{
    const auto found = std::find_if(
        m_attachments.begin(),
        m_attachments.end(),
        [&_key](const auto& _entry) { return _entry.first == _key; });
    if (found == m_attachments.end())
    {
        return nullptr;
    }
    return &found->second;
}

// 本体境界内の一点を取得し、全体境界の計算が不要な可視モデルを安く判別します。
bool ModelRendererComponent::TryGetDrawBoundsProbe(DirectX::XMFLOAT3& _out) const
{
    DirectX::XMMATRIX world;
    if (IsSelected() || !m_model || !MakeWorldMatrix(world)) return false;
    const DirectX::XMMATRIX scaledWorld =
        ModelPresentationMath::MakeMatrix(m_presentation, m_model->GetScaleBase()) * world;
    const std::span<const DirectX::SimpleMath::Matrix> palette = m_skin
        ? std::span<const DirectX::SimpleMath::Matrix>(m_skin->GetBonePalette())
        : std::span<const DirectX::SimpleMath::Matrix>{};
    return !(m_skin && palette.empty()) && m_model->TryGetDrawBoundsProbe(scaledWorld, palette, _out);
}

// 描画と同じ行列・パレット・装備姿勢から現在の包含境界を計算します。
bool ModelRendererComponent::TryGetWorldDrawBounds(DirectX::BoundingBox& _out) const
{
    DirectX::XMMATRIX world;
    if (IsSelected() || !m_model || !MakeWorldMatrix(world)) return false;
    const DirectX::XMMATRIX scaledWorld =
        ModelPresentationMath::MakeMatrix(m_presentation, m_model->GetScaleBase()) * world;
    const std::span<const DirectX::SimpleMath::Matrix> palette = m_skin
        ? std::span<const DirectX::SimpleMath::Matrix>(m_skin->GetBonePalette())
        : std::span<const DirectX::SimpleMath::Matrix>{};
    if (m_skin && palette.empty()) return false;
    DirectX::BoundingBox bounds;
    if (!m_model->TryGetWorldDrawBounds(scaledWorld, palette, bounds)) return false;
    ModelDrawBounds::Extents combined;
    // 中心・半径の丸めを再び外向きに揃え、装備との併合で境界を縮めません。
    const auto includeBox = [&combined](const DirectX::BoundingBox& _box)
    {
        const double center[]{ _box.Center.x, _box.Center.y, _box.Center.z };
        const double extents[]{ _box.Extents.x, _box.Extents.y, _box.Extents.z };
        combined.Include(center, extents);
    };
    includeBox(bounds);
    if (m_skin)
    {
        for (const auto& [key, attachment] : m_attachments)
        {
            (void)key;
            if (!attachment.m_isVisible) continue;
            DirectX::XMMATRIX attachmentWorld;
            if (!TryMakeAttachmentWorldMatrix(attachment, scaledWorld, attachmentWorld)) return false;
            // 装備はDrawAttachmentsと同じ静的シェーダーで描画されます。
            if (!attachment.m_model->TryGetWorldDrawBounds(attachmentWorld, {}, bounds)) return false;
            includeBox(bounds);
        }
    }
    return combined.TryGetBox(_out);
}

// Modelを描画する関数
void ModelRendererComponent::Draw() const
{
    DrawWithStyle({});
}

// 本体と装備の材質を、この描画呼び出しだけ上書きします。
void ModelRendererComponent::DrawWithStyle(const ModelShader::SurfaceStyle& _style) const
{
    DirectX::XMMATRIX worldMatrix;

    if (!m_model)
    {
        return;
    }
    if (!MakeWorldMatrix(worldMatrix))
    {
        return;
    }

    // モデル固有の表示補正をワールド行列へ含めます。
    const DirectX::XMMATRIX scaledWorld =
        ModelPresentationMath::MakeMatrix(m_presentation, m_model->GetScaleBase())
        * worldMatrix;

    DirectX::XMFLOAT4X4 transposedWorld;
    DirectX::XMStoreFloat4x4(
        &transposedWorld,
        DirectX::XMMatrixTranspose(scaledWorld));

    if (m_skin)
    {
        if (!ModelShader::BindSkinned(*m_model, transposedWorld, GetColor(), _style))
        {
            return;
        }
        if (!m_skin->BindBoneBuffer())
        {
            return;
        }
        m_model->Draw(0, 2, false);
		DrawAttachments(scaledWorld, false, _style);
        return;
    }

    if (!ModelShader::Bind(*m_model, transposedWorld, GetColor(), _style))
    {
        return;
    }

    m_model->Draw(0, 2);
	DrawAttachments(scaledWorld, false, _style);
}

// 静的またはスキン用の深度シェーダーでモデルを描画する関数
void ModelRendererComponent::DrawShadowDepth() const
{
    DirectX::XMMATRIX worldMatrix;
    if (!m_model)
    {
        return;
    }
    if (!MakeWorldMatrix(worldMatrix))
    {
        return;
    }

    const DirectX::XMMATRIX scaledWorld =
        ModelPresentationMath::MakeMatrix(m_presentation, m_model->GetScaleBase())
        * worldMatrix;
    DirectX::XMFLOAT4X4 transposedWorld;
    DirectX::XMStoreFloat4x4(
        &transposedWorld,
        DirectX::XMMatrixTranspose(scaledWorld));
	if (ModelShader::DrawShadow(*m_model, transposedWorld, m_skin.get()))
	{
		DrawAttachments(scaledWorld, true);
	}
}

// 描画、影、接点の参照で同じ装備姿勢を使います。
bool ModelRendererComponent::TryMakeAttachmentWorldMatrix(const Attachment& _attachment,
    const DirectX::XMMATRIX& _scaledWorld, DirectX::XMMATRIX& _attachmentWorld) const
{
    if (!m_skin)
    {
        return false;
    }
    if (m_model == nullptr)
    {
        return false;
    }
    if (!_attachment.m_isVisible)
    {
        return false;
    }
    if (!_attachment.m_model)
    {
        return false;
    }
    if (_attachment.m_socketBoneIndex < 0)
    {
        return false;
    }
    const auto& poses = m_skin->GetGlobalPose();
    const auto socketIndex = static_cast<std::size_t>(_attachment.m_socketBoneIndex);
    if (socketIndex >= poses.size())
    {
        return false;
    }
    if (_attachment.m_aim && _attachment.m_aim->m_skeletonPose)
    {
        _attachmentWorld = DirectX::XMLoadFloat4x4(&*_attachment.m_aim->m_skeletonPose) * _scaledWorld;
        return true;
    }
    const float compensation = ModelAttachmentMath::ResolveBodyScaleCompensation(
        m_model->GetScaleBase(), m_presentation.m_uniformScale, _attachment.m_isInheritingBodyScale);
    _attachmentWorld = ModelAttachmentMath::MakeMatrix(_attachment.m_positionOffset,
        _attachment.m_rotationEulerDegrees, _attachment.m_uniformScale, poses[socketIndex], _scaledWorld, compensation);
    return true;
}

bool ModelRendererComponent::TryGetAttachmentWorldPoint(const std::string& _key,
    const Vector3& _localPoint, Vector3& _worldPoint) const
{
    const Attachment* attachment = FindAttachment(_key);
    if (attachment == nullptr)
    {
        return false;
    }
    DirectX::XMMATRIX worldMatrix;
    if (!MakeWorldMatrix(worldMatrix))
    {
        return false;
    }
    if (m_model == nullptr)
    {
        return false;
    }
    const DirectX::XMMATRIX scaledWorld =
        ModelPresentationMath::MakeMatrix(m_presentation, m_model->GetScaleBase()) * worldMatrix;
    DirectX::XMMATRIX attachmentWorld;
    if (!TryMakeAttachmentWorldMatrix(*attachment, scaledWorld, attachmentWorld))
    {
        return false;
    }
    DirectX::XMStoreFloat3(&_worldPoint, DirectX::XMVector3TransformCoord(
        DirectX::XMLoadFloat3(&_localPoint), attachmentWorld));
    return true;
}

// 登録済みアタッチメントを本体描画後に描画する関数
void ModelRendererComponent::DrawAttachments(
	const DirectX::XMMATRIX& _scaledWorld,
	bool _drawShadowDepth, const ModelShader::SurfaceStyle& _style) const
{
    if (!m_skin || m_model == nullptr)
    {
        return;
    }

    for (const auto& [key, attachment] : m_attachments)
    {
        (void)key;
        DirectX::XMMATRIX attachmentWorld;
        if (!TryMakeAttachmentWorldMatrix(attachment, _scaledWorld, attachmentWorld))
        {
            continue;
        }
        DirectX::XMFLOAT4X4 transposedWorld;
        DirectX::XMStoreFloat4x4(
            &transposedWorld,
            DirectX::XMMatrixTranspose(attachmentWorld));
		if (_drawShadowDepth)
		{
			(void)ModelShader::DrawShadow(*attachment.m_model, transposedWorld, nullptr);
		}
		else if (ModelShader::Bind(*attachment.m_model, transposedWorld, GetColor(), _style))
		{
			attachment.m_model->Draw(0, 2);
        }
    }
}
