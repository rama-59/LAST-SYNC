#include "AnimationEditorSystem.h"

#include <algorithm>
#include <cmath>
#include <limits>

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
#include "13-Render/Camera/SceneCamera.h"
#include "13-Render/RenderSystem.h"
#include "EditorPick.h"
#include "EditorLocalOffsetGizmo.h"

// 武器・ボーンの選択とビューポート上のギズモ操作。

using AnimationEditorDetail::MakeWorldMatrix;
using AnimationEditorDetail::TransformBonePosition;

namespace
{
    constexpr float GIZMO_ROTATION_RADIUS_PIXELS = 64.0f;
    constexpr float ATTACHMENT_SCALE_MIN = 0.001f;
    constexpr float ATTACHMENT_SCALE_MAX = 200.0f;
    constexpr float GIZMO_TRANSLATION_SNAP = 0.25f;
    constexpr float GIZMO_ROTATION_SNAP_DEGREES = 15.0f;
    constexpr float GIZMO_SCALE_SNAP = 0.1f;
    constexpr float GIZMO_SCALE_DRAG_SPEED = 0.01f;
    constexpr Vector3 GIZMO_AXES[3] = {
        Vector3{ 1.0f, 0.0f, 0.0f },
        Vector3{ 0.0f, 1.0f, 0.0f },
        Vector3{ 0.0f, 0.0f, 1.0f }
    };
    // 行列の平行移動成分をSimpleMathの座標へ取り出す関数
    Vector3 ExtractMatrixTranslation(const DirectX::XMMATRIX& _matrix)
    {
        DirectX::XMFLOAT4X4 value{};
        DirectX::XMStoreFloat4x4(&value, _matrix);
        return Vector3{ value._41, value._42, value._43 };
    }
}

// 武器アタッチメント用World3Dギズモの入力を処理する関数
void AnimationEditorSystem::UpdateViewportManipulation()
{
    if (!m_isVisible)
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
        return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput && !m_gizmo.IsDragging())
    {
        if (ImGui::IsKeyPressed(ImGuiKey_1))
        {
            m_gizmoMode = GIZMO_MODE::TRANSLATE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_2))
        {
            m_gizmoMode = GIZMO_MODE::ROTATE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_3))
        {
            m_gizmoMode = GIZMO_MODE::SCALE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_X))
        {
            GIZMO_SPACE_MODE* space = &m_weaponGizmoSpace;
            if (m_gizmoTarget == GIZMO_TARGET::BONE)
            {
                space = &m_boneGizmoSpace;
            }
            if (*space == GIZMO_SPACE_MODE::LOCAL)
            {
                *space = GIZMO_SPACE_MODE::WORLD;
            }
            else
            {
                *space = GIZMO_SPACE_MODE::LOCAL;
            }
        }
    }

    const auto updateGizmoPlayback = [this]()
    {
        const bool isDragging = m_gizmo.IsDragging();
        m_runtime.SetEditorCameraKeyboardSuppressed(isDragging);
        if (isDragging == m_isGizmoDragging)
        {
            return;
        }

        GameObject* object = GetPreviewObject();
        ModelRendererComponent* renderer = nullptr;
        if (object != nullptr)
        {
            renderer = object->GetComponent<ModelRendererComponent>();
        }
        if (isDragging)
        {
            m_isGizmoDragging = true;
            m_wasPlayingBeforeGizmoDrag = renderer != nullptr
                && renderer->IsAnimationPlaying();
            if (renderer != nullptr)
            {
                if (m_gizmoTarget == GIZMO_TARGET::WEAPON)
                {
                    m_weaponUndoPose = renderer->GetAttachmentPose("Weapon");
                    m_hasWeaponUndo = true;
                }
                else if (m_selectedBoneIndex >= 0 && renderer->Skin() != nullptr)
                {
                    m_boneUndoCorrection = renderer->Skin()->GetBoneCorrection(
                        static_cast<std::size_t>(m_selectedBoneIndex));
                    m_hasBoneUndo = true;
                }
                renderer->SetAnimationPlaying(false);
            }
        }
        else
        {
            if (renderer != nullptr)
            {
                renderer->SetAnimationPlaying(m_wasPlayingBeforeGizmoDrag);
            }
            m_isGizmoDragging = false;
            m_hasWorldGizmoDrag = false;
        }
    };

    const ImVec2 mouse = io.MousePos;
    const bool isPressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool isDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool isReleased = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const bool wasDragging = m_gizmo.IsDragging();
    const bool canStartViewportManipulation = m_fixedLayout.m_isValid
        && m_fixedLayout.m_previewArea.Contains(mouse.x, mouse.y);

    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z) && !m_isGizmoDragging)
    {
        GameObject* object = GetPreviewObject();
        ModelRendererComponent* renderer = nullptr;
        if (object != nullptr)
        {
            renderer = object->GetComponent<ModelRendererComponent>();
        }
        if (renderer != nullptr && m_hasWeaponUndo && m_gizmoTarget == GIZMO_TARGET::WEAPON)
        {
            renderer->ApplyAttachmentPose("Weapon", m_weaponUndoPose);
            CaptureWeaponPose(*renderer, true);
            m_hasWeaponUndo = false;
        }
        else if (renderer != nullptr && m_hasBoneUndo && m_gizmoTarget == GIZMO_TARGET::BONE
            && renderer->Skin() != nullptr && m_selectedBoneIndex >= 0)
        {
            const auto& skeleton = renderer->GetModel()->GetSkeleton();
            if (static_cast<std::size_t>(m_selectedBoneIndex) < skeleton.size())
            {
                renderer->Skin()->SetBoneCorrection(skeleton[static_cast<std::size_t>(m_selectedBoneIndex)].m_name, m_boneUndoCorrection);
            }
            m_selectedBoneCorrection = m_boneUndoCorrection;
            m_hasBoneUndo = false;
        }
    }

    GizmoDrawDesc desc;
    bool hasDesc = false;
    if (m_gizmoTarget == GIZMO_TARGET::BONE)
    {
        hasDesc = BuildBoneGizmoDesc(desc);
    }
    else
    {
        hasDesc = BuildWeaponGizmoDesc(desc);
    }
    if (!wasDragging && isPressed && !io.WantCaptureMouse && canStartViewportManipulation)
    {
        GizmoHandleHit hovered{};
        if (hasDesc)
        {
            hovered = EditorGizmo::HitTest(desc, mouse);
        }
        if (hovered.m_handleId < 0)
        {
            const bool selectedBone = PickBone(mouse);
            if (!selectedBone && m_gizmoTarget == GIZMO_TARGET::BONE)
            {
                m_gizmoTarget = GIZMO_TARGET::WEAPON;
            }
            if (m_gizmoTarget == GIZMO_TARGET::BONE)
            {
                hasDesc = BuildBoneGizmoDesc(desc);
            }
            else
            {
                hasDesc = BuildWeaponGizmoDesc(desc);
            }
        }
    }
    if (!hasDesc)
    {
        m_gizmo.CancelDrag();
        m_hasWorldGizmoDrag = false;
        updateGizmoPlayback();
        return;
    }

    const GizmoHandleHit active = m_gizmo.Update(
        desc,
        mouse,
        isDown,
        isPressed && !io.WantCaptureMouse && canStartViewportManipulation,
        isReleased);
    if (!wasDragging && m_gizmo.IsDragging())
    {
        updateGizmoPlayback();
        if (!BeginWorldGizmoDrag(active.m_handleId, desc))
        {
            if (m_gizmoTarget == GIZMO_TARGET::WEAPON)
            {
                m_hasWeaponUndo = false;
            }
            else
            {
                m_hasBoneUndo = false;
            }
            m_gizmo.CancelDrag();
            updateGizmoPlayback();
            return;
        }
    }
    if (active.m_handleId >= 0 && m_gizmo.ConsumedDragThisFrame() && m_hasWorldGizmoDrag)
    {
        if (m_gizmoTarget == GIZMO_TARGET::BONE)
        {
            ApplyBoneGizmoDrag(active.m_handleId, desc);
        }
        else
        {
            ApplyWeaponGizmoDrag(active.m_handleId, desc);
        }
    }
    updateGizmoPlayback();
    desc.m_hoveredHandle = -1;
    if (!io.WantCaptureMouse && canStartViewportManipulation)
    {
        desc.m_hoveredHandle = EditorGizmo::HitTest(desc, mouse).m_handleId;
    }
    m_gizmo.Draw(desc);
}

// World3Dギズモのドラッグ開始時の姿勢とレイ計算基準を保存する関数
bool AnimationEditorSystem::BeginWorldGizmoDrag(int _handleId, const GizmoDrawDesc& _desc)
{
    Vector3 center;
    GizmoAxisBasis basis;
    bool hasFrame = false;
    if (m_gizmoTarget == GIZMO_TARGET::BONE)
    {
        hasFrame = BuildBoneGizmoFrame(center, basis);
    }
    else
    {
        hasFrame = BuildWeaponGizmoFrame(center, basis);
    }
    if (!hasFrame)
    {
        return false;
    }

    WorldGizmoFrame frame{};
    frame.m_center = center;
    frame.m_basis = basis;
    frame.m_mode = m_gizmoMode;
    frame.m_rotationRadiusPixels = GIZMO_ROTATION_RADIUS_PIXELS;
    SceneCamera& camera = m_runtime.GetRenderSystem().GetCamera();
    m_dragView = camera.GetView(false);
    m_dragProjection = camera.GetProj(false);
    m_dragScreenSize = ImVec2(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    m_dragViewportOffset = ImGui::GetMainViewport()->Pos;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const EditorRay startRay = ScreenPointToRay(
        m_dragView,
        m_dragProjection,
        ImVec2(mouse.x - m_dragViewportOffset.x, mouse.y - m_dragViewportOffset.y),
        m_dragScreenSize);
    const DirectX::XMMATRIX inverseView = DirectX::XMMatrixInverse(
        nullptr,
        DirectX::XMLoadFloat4x4(&m_dragView));
    m_dragViewDirection = Vector3(inverseView.r[2]);
    m_hasWorldGizmoDrag = ::BeginWorldGizmoDrag(
        frame,
        _desc,
        m_dragView,
        m_dragProjection,
        m_dragScreenSize,
        m_dragViewportOffset,
        mouse,
        startRay,
        m_dragViewDirection,
        _handleId,
        m_worldGizmoDrag);
    return m_hasWorldGizmoDrag;
}

// 武器ギズモの中心と軸基底を求める関数
bool AnimationEditorSystem::BuildWeaponGizmoFrame(
    Vector3& _center,
    GizmoAxisBasis& _basis) const
{
    GameObject* object = const_cast<AnimationEditorSystem*>(this)->GetPreviewObject();
    const ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    const Model* model = nullptr;
    const SkinnedModelInstance* skin = nullptr;
    const ModelRendererComponent::Attachment* attachment = nullptr;
    if (renderer != nullptr)
    {
        if (renderer->GetModel() != nullptr)
        {
            model = renderer->GetModel().get();
        }
        skin = renderer->Skin();
        attachment = renderer->FindAttachment("Weapon");
    }
    if (object == nullptr || renderer == nullptr || model == nullptr || skin == nullptr
        || attachment == nullptr || attachment->m_model == nullptr
        || attachment->m_socketBoneIndex < 0)
    {
        return false;
    }

    if (m_isApplyingClipAttachment && skin->GetCurrentClipName() != m_appliedClipAttachmentClip)
    {
        return false;
    }
    const std::size_t socketIndex = static_cast<std::size_t>(attachment->m_socketBoneIndex);
    const auto& poses = skin->GetGlobalPose();
    if (socketIndex >= poses.size())
    {
        return false;
    }

    const Transform& transform = object->GetTransform();
    const DirectX::XMMATRIX scaledWorld =
        ModelPresentationMath::MakeMatrix(renderer->GetPresentation(), model->GetScaleBase())
        * MakeWorldMatrix(transform);
    const float compensation = ModelAttachmentMath::ResolveBodyScaleCompensation(
        model->GetScaleBase(),
        renderer->GetPresentation().m_uniformScale,
        attachment->m_isInheritingBodyScale);
    const DirectX::XMMATRIX parentMatrix =
        DirectX::XMLoadFloat4x4(&poses[socketIndex]) * scaledWorld;
    const DirectX::XMMATRIX attachmentWorld = ModelAttachmentMath::MakeMatrix(
        attachment->m_positionOffset,
        attachment->m_rotationEulerDegrees,
        attachment->m_uniformScale,
        poses[socketIndex],
        scaledWorld,
        compensation);
    _center = ExtractMatrixTranslation(attachmentWorld);
    if (m_weaponGizmoSpace == GIZMO_SPACE_MODE::LOCAL)
    {
        _basis = MakeLocalAxisBasis(parentMatrix);
    }
    else
    {
        _basis = GizmoAxisBasis{};
    }
    return true;
}

// 武器アタッチメントの現在姿勢からWorld3Dギズモ描画値を生成する関数
bool AnimationEditorSystem::BuildWeaponGizmoDesc(GizmoDrawDesc& _desc) const
{
    Vector3 center;
    GizmoAxisBasis basis;
    if (!BuildWeaponGizmoFrame(center, basis))
    {
        return false;
    }

    WorldGizmoFrame frame{};
    frame.m_center = center;
    frame.m_basis = basis;
    frame.m_mode = m_gizmoMode;
    frame.m_rotationRadiusPixels = GIZMO_ROTATION_RADIUS_PIXELS;
    SceneCamera& camera = m_runtime.GetRenderSystem().GetCamera();
    const ImVec2 screenSize(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    return BuildWorldGizmoDesc(
        frame, camera.GetView(false), camera.GetProj(false), screenSize,
        ImGui::GetMainViewport()->Pos, _desc);
}

// 武器アタッチメントへWorld3Dギズモのドラッグ差分を反映する関数
void AnimationEditorSystem::ApplyWeaponGizmoDrag(int _handleId, const GizmoDrawDesc&)
{
    GameObject* object = GetPreviewObject();
    ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    Model* model = nullptr;
    SkinnedModelInstance* skin = nullptr;
    ModelRendererComponent::Attachment* attachment = nullptr;
    if (renderer != nullptr)
    {
        if (renderer->GetModel() != nullptr)
        {
            model = renderer->GetModel().get();
        }
        skin = renderer->Skin();
        attachment = renderer->FindAttachment("Weapon");
    }
    if (object == nullptr || renderer == nullptr || model == nullptr || skin == nullptr
        || attachment == nullptr || attachment->m_socketBoneIndex < 0)
    {
        return;
    }

    const std::size_t socketIndex = static_cast<std::size_t>(attachment->m_socketBoneIndex);
    const auto& poses = skin->GetGlobalPose();
    if (socketIndex >= poses.size())
    {
        return;
    }

    if (!m_hasWorldGizmoDrag)
    {
        return;
    }

    int axisIndex = -1;
    if (_handleId >= 10 && _handleId <= 12)
    {
        axisIndex = _handleId - 10;
    }
    const KeyboardInput& keyboard = m_runtime.GetWindowSystem().GetKeyboard();
    const bool isSnap = keyboard.IsDown(VK_SHIFT);
    float translationSnap = 0.0f;
    float rotationSnap = 0.0f;
    float scaleSnap = 0.0f;
    if (isSnap)
    {
        translationSnap = GIZMO_TRANSLATION_SNAP;
        rotationSnap = GIZMO_ROTATION_SNAP_DEGREES;
        scaleSnap = GIZMO_SCALE_SNAP;
    }
    const EditorRay ray = ScreenPointToRay(
        m_dragView,
        m_dragProjection,
        ImVec2(
            ImGui::GetIO().MousePos.x - m_dragViewportOffset.x,
            ImGui::GetIO().MousePos.y - m_dragViewportOffset.y),
        m_dragScreenSize);
    const Transform& transform = object->GetTransform();
    const DirectX::XMMATRIX scaledWorld =
        ModelPresentationMath::MakeMatrix(renderer->GetPresentation(), model->GetScaleBase())
        * MakeWorldMatrix(transform);
    const DirectX::XMMATRIX parentMatrix =
        DirectX::XMLoadFloat4x4(&poses[socketIndex]) * scaledWorld;
    if (m_worldGizmoDrag.m_frame.m_mode == GIZMO_MODE::TRANSLATE)
    {
        Vector3 worldOffset{};
        if (axisIndex >= 0)
        {
            float amount = 0.0f;
            if (!ComputeWorldGizmoAxisAmount(m_worldGizmoDrag, ray, amount))
            {
                return;
            }
            worldOffset = m_worldGizmoDrag.m_axis
                * SnapDragAmount(amount, translationSnap);
        }
        else if (_handleId >= 15 && _handleId <= 17)
        {
            Vector3 planeOffset;
            if (!ComputeWorldGizmoPlaneOffset(m_worldGizmoDrag, ray, planeOffset))
            {
                return;
            }
            const int normalAxis = _handleId - 15;
            for (int index = 0; index < 3; ++index)
            {
                if (index == normalAxis)
                {
                    continue;
                }
                const Vector3 axis = m_worldGizmoDrag.m_frame.m_basis.m_axes[index];
                worldOffset += axis * SnapDragAmount(
                    planeOffset.Dot(axis), translationSnap);
            }
        }
        else
        {
            return;
        }
        const Vector3 localDelta = ConvertWorldDeltaToLocalOffset(
            worldOffset,
            parentMatrix);
        const float compensation = ModelAttachmentMath::ResolveBodyScaleCompensation(
            model->GetScaleBase(),
            renderer->GetPresentation().m_uniformScale,
            attachment->m_isInheritingBodyScale);
        float safeCompensation = 1.0f;
        if (compensation > 0.0f)
        {
            safeCompensation = compensation;
        }
        attachment->m_positionOffset = m_weaponUndoPose.m_positionOffset
            + localDelta / safeCompensation;
    }
    else if (m_worldGizmoDrag.m_frame.m_mode == GIZMO_MODE::ROTATE
        && (axisIndex >= 0 || _handleId == 14))
    {
        const float angleDegrees = SnapDragAmount(
            ComputeWorldGizmoRotationDegrees(m_worldGizmoDrag, ImGui::GetIO().MousePos),
            rotationSnap);
        Vector3 localAxis;
        if (m_weaponGizmoSpace == GIZMO_SPACE_MODE::LOCAL && axisIndex >= 0)
        {
            localAxis = GIZMO_AXES[axisIndex];
        }
        else
        {
            localAxis = ConvertWorldDeltaToLocalOffset(m_worldGizmoDrag.m_axis, parentMatrix);
        }
        const float localAxisLength = localAxis.Length();
        if (std::isfinite(localAxisLength)
            && localAxisLength > 0.000001f)
        {
            localAxis /= localAxisLength;
            attachment->m_rotationEulerDegrees =
                ComposeEulerDegreesWithAxisRotation(
                    m_weaponUndoPose.m_rotationEulerDegrees,
                    localAxis,
                    angleDegrees);
        }
    }
    else if (m_worldGizmoDrag.m_frame.m_mode == GIZMO_MODE::SCALE
        && (_handleId == 13 || (_handleId >= 10 && _handleId <= 12)))
    {
        float amount = 0.0f;
        if (_handleId == 13)
        {
            const ImVec2 total = m_gizmo.DragTotalScreen();
            amount = (total.x - total.y) * GIZMO_SCALE_DRAG_SPEED;
        }
        else if (!ComputeWorldGizmoAxisAmount(m_worldGizmoDrag, ray, amount))
        {
            return;
        }
        attachment->m_uniformScale = (std::clamp)(
            m_weaponUndoPose.m_uniformScale + SnapDragAmount(
                amount, scaleSnap),
            ATTACHMENT_SCALE_MIN,
            ATTACHMENT_SCALE_MAX);
    }
    CaptureWeaponPose(*renderer, true);
}

// ボーンギズモの中心と軸基底を求める関数
bool AnimationEditorSystem::BuildBoneGizmoFrame(
    Vector3& _center,
    GizmoAxisBasis& _basis) const
{
    if (m_selectedBoneIndex < 0)
    {
        return false;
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
    if (object == nullptr || renderer == nullptr || model == nullptr || skin == nullptr)
    {
        return false;
    }

    const std::size_t boneIndex = static_cast<std::size_t>(m_selectedBoneIndex);
    const auto& skeleton = model->GetSkeleton();
    const auto& parentMatrices = skin->GetGlobalPoseBeforeSelfCorrection();
    const auto& poses = skin->GetGlobalPose();
    if (boneIndex >= skeleton.size() || boneIndex >= poses.size()
        || boneIndex >= parentMatrices.size()
        || !skeleton[boneIndex].m_hasVertexWeight)
    {
        return false;
    }

    const Transform& transform = object->GetTransform();
    const DirectX::XMMATRIX modelMatrix =
        ModelPresentationMath::MakeMatrix(renderer->GetPresentation(), model->GetScaleBase())
        * MakeWorldMatrix(transform);
    const DirectX::XMFLOAT3 worldPosition = TransformBonePosition(
        poses[boneIndex], modelMatrix);
    _center = Vector3{ worldPosition.x, worldPosition.y, worldPosition.z };
    const DirectX::XMMATRIX parentMatrix =
        DirectX::XMLoadFloat4x4(&parentMatrices[boneIndex]) * modelMatrix;
    if (m_boneGizmoSpace == GIZMO_SPACE_MODE::LOCAL)
    {
        _basis = MakeLocalAxisBasis(parentMatrix);
    }
    else
    {
        _basis = GizmoAxisBasis{};
    }
    return true;
}

// 選択ボーンの現在姿勢からWorld3Dギズモ描画値を生成する関数
bool AnimationEditorSystem::BuildBoneGizmoDesc(GizmoDrawDesc& _desc) const
{
    if (m_gizmoMode == GIZMO_MODE::SCALE)
    {
        return false;
    }
    Vector3 center;
    GizmoAxisBasis basis;
    if (!BuildBoneGizmoFrame(center, basis))
    {
        return false;
    }

    WorldGizmoFrame frame{};
    frame.m_center = center;
    frame.m_basis = basis;
    frame.m_mode = m_gizmoMode;
    frame.m_rotationRadiusPixels = GIZMO_ROTATION_RADIUS_PIXELS;
    SceneCamera& camera = m_runtime.GetRenderSystem().GetCamera();
    const ImVec2 screenSize(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    return BuildWorldGizmoDesc(
        frame, camera.GetView(false), camera.GetProj(false), screenSize,
        ImGui::GetMainViewport()->Pos, _desc);
}

// 選択ボーンへWorld3Dギズモのドラッグ差分を反映する関数
void AnimationEditorSystem::ApplyBoneGizmoDrag(int _handleId, const GizmoDrawDesc&)
{
    if (m_selectedBoneIndex < 0)
    {
        return;
    }

    GameObject* object = GetPreviewObject();
    ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    Model* model = nullptr;
    SkinnedModelInstance* skin = nullptr;
    if (renderer != nullptr)
    {
        if (renderer->GetModel() != nullptr)
        {
            model = renderer->GetModel().get();
        }
        skin = renderer->Skin();
    }
    if (object == nullptr || renderer == nullptr || model == nullptr || skin == nullptr)
    {
        return;
    }

    const std::size_t boneIndex = static_cast<std::size_t>(m_selectedBoneIndex);
    const auto& skeleton = model->GetSkeleton();
    const auto& parentMatrices = skin->GetGlobalPoseBeforeSelfCorrection();
    if (boneIndex >= skeleton.size() || boneIndex >= parentMatrices.size()
        || !skeleton[boneIndex].m_hasVertexWeight)
    {
        return;
    }

    if (!m_hasWorldGizmoDrag)
    {
        return;
    }

    BoneCorrection correction = m_boneUndoCorrection;
    int axisIndex = -1;
    if (_handleId >= 10 && _handleId <= 12)
    {
        axisIndex = _handleId - 10;
    }
    const KeyboardInput& keyboard = m_runtime.GetWindowSystem().GetKeyboard();
    const bool isSnap = keyboard.IsDown(VK_SHIFT);
    float translationSnap = 0.0f;
    float rotationSnap = 0.0f;
    if (isSnap)
    {
        translationSnap = GIZMO_TRANSLATION_SNAP;
        rotationSnap = GIZMO_ROTATION_SNAP_DEGREES;
    }
    const EditorRay ray = ScreenPointToRay(
        m_dragView,
        m_dragProjection,
        ImVec2(
            ImGui::GetIO().MousePos.x - m_dragViewportOffset.x,
            ImGui::GetIO().MousePos.y - m_dragViewportOffset.y),
        m_dragScreenSize);
    if (m_worldGizmoDrag.m_frame.m_mode == GIZMO_MODE::TRANSLATE)
    {
        Vector3 worldOffset{};
        if (axisIndex >= 0)
        {
            float amount = 0.0f;
            if (!ComputeWorldGizmoAxisAmount(m_worldGizmoDrag, ray, amount))
            {
                return;
            }
            worldOffset = m_worldGizmoDrag.m_axis
                * SnapDragAmount(amount, translationSnap);
        }
        else if (_handleId >= 15 && _handleId <= 17)
        {
            Vector3 planeOffset;
            if (!ComputeWorldGizmoPlaneOffset(m_worldGizmoDrag, ray, planeOffset))
            {
                return;
            }
            const int normalAxis = _handleId - 15;
            for (int index = 0; index < 3; ++index)
            {
                if (index == normalAxis)
                {
                    continue;
                }
                const Vector3 axis = m_worldGizmoDrag.m_frame.m_basis.m_axes[index];
                worldOffset += axis * SnapDragAmount(
                    planeOffset.Dot(axis), translationSnap);
            }
        }
        else
        {
            return;
        }
        const Transform& transform = object->GetTransform();
        const DirectX::XMMATRIX modelMatrix =
            ModelPresentationMath::MakeMatrix(renderer->GetPresentation(), model->GetScaleBase())
            * MakeWorldMatrix(transform);
        const Vector3 localDelta = ConvertWorldDeltaToLocalOffset(
            worldOffset,
            DirectX::XMLoadFloat4x4(&parentMatrices[boneIndex]) * modelMatrix);
        correction.m_positionOffset = m_boneUndoCorrection.m_positionOffset + localDelta;
    }
    else if (m_worldGizmoDrag.m_frame.m_mode == GIZMO_MODE::ROTATE
        && (axisIndex >= 0 || _handleId == 14))
    {
        const Transform& transform = object->GetTransform();
        const DirectX::XMMATRIX modelMatrix =
            ModelPresentationMath::MakeMatrix(renderer->GetPresentation(), model->GetScaleBase())
            * MakeWorldMatrix(transform);
        const float angleDegrees = SnapDragAmount(
            ComputeWorldGizmoRotationDegrees(m_worldGizmoDrag, ImGui::GetIO().MousePos),
            rotationSnap);
        Vector3 localAxis;
        if (m_boneGizmoSpace == GIZMO_SPACE_MODE::LOCAL && axisIndex >= 0)
        {
            localAxis = GIZMO_AXES[axisIndex];
        }
        else
        {
            localAxis = ConvertWorldDeltaToLocalOffset(
                m_worldGizmoDrag.m_axis,
                DirectX::XMLoadFloat4x4(&parentMatrices[boneIndex]) * modelMatrix);
        }
        const float localAxisLength = localAxis.Length();
        if (std::isfinite(localAxisLength)
            && localAxisLength > 0.000001f)
        {
            localAxis /= localAxisLength;
            correction.m_rotationEulerDegrees =
                ComposeEulerDegreesWithAxisRotation(
                    m_boneUndoCorrection.m_rotationEulerDegrees,
                    localAxis,
                    angleDegrees);
        }
    }

    skin->SetBoneCorrection(skeleton[boneIndex].m_name, correction);
    m_selectedBoneCorrection = correction;
}

// 指定スクリーン点のスケルトン関節を選択する関数
bool AnimationEditorSystem::PickBone(ImVec2 _screenPoint)
{
    if (!m_showSkeleton)
    {
        m_selectedBoneIndex = -1;
        m_selectedBoneCorrection = {};
        return false;
    }

    GameObject* object = GetPreviewObject();
    ModelRendererComponent* renderer = nullptr;
    if (object != nullptr)
    {
        renderer = object->GetComponent<ModelRendererComponent>();
    }
    Model* model = nullptr;
    SkinnedModelInstance* skin = nullptr;
    if (renderer != nullptr)
    {
        if (renderer->GetModel() != nullptr)
        {
            model = renderer->GetModel().get();
        }
        skin = renderer->Skin();
    }
    if (object == nullptr || renderer == nullptr || model == nullptr || skin == nullptr)
    {
        return false;
    }

    SceneCamera& camera = m_runtime.GetRenderSystem().GetCamera();
    const DirectX::XMFLOAT4X4 view = camera.GetView(false);
    const DirectX::XMFLOAT4X4 projection = camera.GetProj(false);
    const ImVec2 screenSize(
        static_cast<float>(m_runtime.GetWindowSystem().GetClientWidth()),
        static_cast<float>(m_runtime.GetWindowSystem().GetClientHeight()));
    const ImVec2 viewportPosition = ImGui::GetMainViewport()->Pos;
    const Transform& transform = object->GetTransform();
    const DirectX::XMMATRIX modelMatrix =
        ModelPresentationMath::MakeMatrix(renderer->GetPresentation(), model->GetScaleBase())
        * MakeWorldMatrix(transform);
    const DirectX::XMFLOAT3 cameraPosition = camera.GetPos();
    const auto& poses = skin->GetGlobalPose();
    const auto& skeleton = model->GetSkeleton();
    constexpr float BONE_PICK_RADIUS_PIXELS = 12.0f;
    const float radiusSquared = BONE_PICK_RADIUS_PIXELS * BONE_PICK_RADIUS_PIXELS;
    float nearestCameraDistanceSquared = (std::numeric_limits<float>::max)();
    int pickedBoneIndex = -1;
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
        ImVec2 projected;
        if (!ProjectWorldToScreen(
            view,
            projection,
            worldPoint,
            screenSize,
            projected))
        {
            continue;
        }
        projected.x += viewportPosition.x;
        projected.y += viewportPosition.y;
        const float screenDistanceSquared =
            (projected.x - _screenPoint.x) * (projected.x - _screenPoint.x)
            + (projected.y - _screenPoint.y) * (projected.y - _screenPoint.y);
        if (screenDistanceSquared > radiusSquared)
        {
            continue;
        }
        const float cameraDistanceSquared =
            (worldPosition.x - cameraPosition.x) * (worldPosition.x - cameraPosition.x)
            + (worldPosition.y - cameraPosition.y) * (worldPosition.y - cameraPosition.y)
            + (worldPosition.z - cameraPosition.z) * (worldPosition.z - cameraPosition.z);
        if (cameraDistanceSquared < nearestCameraDistanceSquared)
        {
            nearestCameraDistanceSquared = cameraDistanceSquared;
            pickedBoneIndex = static_cast<int>(index);
        }
    }

    if (pickedBoneIndex < 0)
    {
        m_selectedBoneIndex = -1;
        m_selectedBoneCorrection = {};
        return false;
    }

    m_selectedBoneIndex = pickedBoneIndex;
    m_selectedBoneCorrection = skin->GetBoneCorrection(
        static_cast<std::size_t>(pickedBoneIndex));
    m_gizmoTarget = GIZMO_TARGET::BONE;
    return true;
}
