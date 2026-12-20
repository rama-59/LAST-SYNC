#include "PlayerRendererComponent.h"

#include "06-World/GameObject.h"
#include "HKGameShared/World/PlayerPresentation.h"
#include "13-Render/Core/Geometory.h"

namespace
{
    constexpr float INDICATOR_WIDTH_SCALE = 0.3f; //!< 本体幅に対する突起幅の比率です。
    constexpr float INDICATOR_HEIGHT_SCALE = 0.25f; //!< 本体高さに対する突起高さの比率です。
    constexpr float INDICATOR_DEPTH_SCALE = 0.4f; //!< 本体奥行きに対する突起奥行きの比率です。
    constexpr DirectX::XMFLOAT4 INDICATOR_COLOR{ 1.0f, 1.0f, 1.0f, 1.0f }; //!< 突起の色です。

    // 代替ボックスの底面を固定したまま高さを変え、描画とカリングに同じ行列を渡します。
    DirectX::XMMATRIX BodyWorld(float weight, const DirectX::XMMATRIX& world)
    {
        if (weight <= 0.0f) return world;
        const float ratio = PlayerPresentation::GetVisualHalfHeight(weight) / PlayerBody::GetHalfHeight();
        return DirectX::XMMatrixScaling(1, ratio, 1)
            * DirectX::XMMatrixTranslation(0, (ratio - 1.0f) * 0.5f, 0) * world;
    }

    // 描画と境界計算で同じ突起のワールド行列を使います。
    DirectX::XMMATRIX IndicatorWorld(const GameObject& owner, float weight)
    {
        const Transform& renderTransform = owner.GetRenderTransform();
        const float indicatorDepth = renderTransform.m_scale.z * INDICATOR_DEPTH_SCALE;

        const DirectX::XMMATRIX indicatorScale = DirectX::XMMatrixScaling(
            renderTransform.m_scale.x * INDICATOR_WIDTH_SCALE,
            PlayerPresentation::GetVisualHalfHeight(weight) * 2.0f * INDICATOR_HEIGHT_SCALE,
            indicatorDepth);
        const DirectX::XMMATRIX indicatorLocalTranslation =
            DirectX::XMMatrixTranslation(
                0.0f,
                PlayerPresentation::GetVisualViewOffset(weight),
                PlayerPresentation::FIRE_ORIGIN_FORWARD_OFFSET);
        const DirectX::XMMATRIX ownerRotation = DirectX::XMMatrixRotationQuaternion(
            DirectX::XMLoadFloat4(&renderTransform.m_rotation));
        const DirectX::XMMATRIX ownerTranslation = DirectX::XMMatrixTranslation(
            renderTransform.m_position.x,
            renderTransform.m_position.y,
            renderTransform.m_position.z);
        return
            indicatorScale * indicatorLocalTranslation * ownerRotation * ownerTranslation;
    }
}

// 代替モデルでも、壁の端から方向表示だけが見える場合は描画を残します。
bool PlayerRendererComponent::TryGetWorldDrawBounds(DirectX::BoundingBox& out) const
{
    DirectX::XMMATRIX world;
    if (IsSelected() || !MakeWorldMatrix(world)) return false;
    const DirectX::BoundingBox unit({0, 0, 0}, {.5f, .5f, .5f});
    DirectX::BoundingBox body, nose;
    unit.Transform(body, BodyWorld(m_crouchWeight, world));
    unit.Transform(nose, IndicatorWorld(*GetOwner(), m_crouchWeight));
    DirectX::BoundingBox::CreateMerged(out, body, nose);
    return true;
}

// プレイヤー本体と向きを示す突起を描画する関数
void PlayerRendererComponent::Draw() const
{
    DirectX::XMMATRIX world;
    if (!MakeWorldMatrix(world)) return;
    DirectX::XMFLOAT4X4 transposed;
    DirectX::XMStoreFloat4x4(&transposed, DirectX::XMMatrixTranspose(BodyWorld(m_crouchWeight, world)));
    Geometory::SetWorld(transposed);
    Geometory::SetColor(GetColor());

    Geometory::DrawBox();
    DrawSelectionBoxOutline();
    DrawDirectionIndicator();
}

// 補間済み描画Transformを使って所有元の前方(+Z)へ突起を描画する関数
void PlayerRendererComponent::DrawDirectionIndicator() const
{
    const GameObject* owner = GetOwner();
    if (owner == nullptr)
    {
        return;
    }

    // 本体と鼻で同じ時間軸を使い、予測補正やSnapshot補間中も一体で描画します。
    const auto indicatorWorldMatrix = IndicatorWorld(*owner, m_crouchWeight);
    DirectX::XMFLOAT4X4 transposedWorld;
    DirectX::XMStoreFloat4x4(
        &transposedWorld,
        DirectX::XMMatrixTranspose(indicatorWorldMatrix));
    Geometory::SetWorld(transposedWorld);
    Geometory::SetColor(INDICATOR_COLOR);
    Geometory::DrawBox();
}
