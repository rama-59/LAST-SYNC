#include "RendererComponent.h"

#include "06-World/GameObject.h"
#include "13-Render/Core/DirectX.h"
#include "13-Render/Core/Geometory.h"

#include <array>

namespace
{
    constexpr float SELECTION_OUTLINE_SIZE = 0.08f;
    constexpr DirectX::XMFLOAT4 SELECTION_OUTLINE_COLOR{
        0.08f,
        0.08f,
        0.08f,
        1.0f
    };
}

// 描画用の単位立方体を基準に、マップ上での外接箱を確定します。
void RendererComponent::CacheStaticUnitBounds()
{
    DirectX::XMMATRIX world;
    if (MakeWorldMatrix(world))
    {
        const DirectX::BoundingBox unitBox({ 0.0f, 0.0f, 0.0f }, { 0.5f, 0.5f, 0.5f });
        unitBox.Transform(m_staticDrawBounds.emplace(), world);
    }
}

// 動的な箱と選択中の縁取りは、静的な境界による除外の対象外です。
const DirectX::BoundingBox* RendererComponent::GetStaticDrawBounds() const
{
    return m_staticDrawBounds && !IsSelected() ? &*m_staticDrawBounds : nullptr;
}

// 描画色を設定する関数
void RendererComponent::SetColor(float _red, float _green, float _blue, float _alpha)
{
    m_color = DirectX::XMFLOAT4(_red, _green, _blue, _alpha);
}

// 描画色を取得する関数
DirectX::XMFLOAT4 RendererComponent::GetColor() const
{
    return m_color;
}

// 選択中の縁取り表示を設定する関数
void RendererComponent::SetSelected(bool _isSelected)
{
    m_isSelected = _isSelected;
}

// 既定の深度描画として通常描画を呼び出す関数
void RendererComponent::DrawShadowDepth() const
{
    Draw();
}

// TransformからワールドDirectX行列を作る関数
bool RendererComponent::MakeWorldMatrix(DirectX::XMMATRIX& _worldMatrix) const
{
    const GameObject* owner = GetOwner();

    if (owner == nullptr)
    {
        return false;
    }

    const Transform& transform = owner->GetRenderTransform();
    const DirectX::XMMATRIX scaling = DirectX::XMMatrixScaling(
        transform.m_scale.x,
        transform.m_scale.y,
        transform.m_scale.z);
    const DirectX::XMMATRIX rotation = DirectX::XMMatrixRotationQuaternion(
        DirectX::XMLoadFloat4(&transform.m_rotation));
    const DirectX::XMMATRIX translation = DirectX::XMMatrixTranslation(
        transform.m_position.x,
        transform.m_position.y,
        transform.m_position.z);

    _worldMatrix = scaling * rotation * translation;

    return true;
}

// Geometoryへワールド行列と色を設定する関数
bool RendererComponent::ApplyGeometoryState() const
{
    DirectX::XMMATRIX worldMatrix;

    if (!MakeWorldMatrix(worldMatrix))
    {
        return false;
    }

    DirectX::XMFLOAT4X4 transposedWorld;
    DirectX::XMStoreFloat4x4(
        &transposedWorld,
        DirectX::XMMatrixTranspose(worldMatrix));

    Geometory::SetWorld(transposedWorld);
    Geometory::SetColor(m_color);

    return true;
}

// 選択中のプリミティブを濃色で少し拡大して描く状態を設定する関数
bool RendererComponent::ApplySelectionOutlineState() const
{
    if (!m_isSelected)
    {
        return false;
    }

    const GameObject* owner = GetOwner();
    if (owner == nullptr)
    {
        return false;
    }

    const Transform& transform = owner->GetRenderTransform();
    const DirectX::XMMATRIX scaling = DirectX::XMMatrixScaling(
        transform.m_scale.x + SELECTION_OUTLINE_SIZE,
        transform.m_scale.y + SELECTION_OUTLINE_SIZE,
        transform.m_scale.z + SELECTION_OUTLINE_SIZE);
    const DirectX::XMMATRIX rotation = DirectX::XMMatrixRotationQuaternion(
        DirectX::XMLoadFloat4(&transform.m_rotation));
    const DirectX::XMMATRIX translation = DirectX::XMMatrixTranslation(
        transform.m_position.x,
        transform.m_position.y,
        transform.m_position.z);
    DirectX::XMFLOAT4X4 transposedWorld;
    DirectX::XMStoreFloat4x4(
        &transposedWorld,
        DirectX::XMMatrixTranspose(scaling * rotation * translation));

    Geometory::SetWorld(transposedWorld);
    Geometory::SetColor(SELECTION_OUTLINE_COLOR);
    SetCullingMode(D3D11_CULL_FRONT);
    return true;
}

// 選択縁取り用に変更したカリング設定を通常描画へ戻す関数
void RendererComponent::RestoreSelectionOutlineState() const
{
    SetCullingMode(D3D11_CULL_NONE);
}

// 選択中のBoxを濃色の12辺で縁取り描画する関数
void RendererComponent::DrawSelectionBoxOutline() const
{
    if (!m_isSelected)
    {
        return;
    }

    const GameObject* owner = GetOwner();
    if (owner == nullptr)
    {
        return;
    }

    const Transform& transform = owner->GetRenderTransform();
    const DirectX::XMMATRIX scaling = DirectX::XMMatrixScaling(
        transform.m_scale.x + SELECTION_OUTLINE_SIZE,
        transform.m_scale.y + SELECTION_OUTLINE_SIZE,
        transform.m_scale.z + SELECTION_OUTLINE_SIZE);
    const DirectX::XMMATRIX rotation = DirectX::XMMatrixRotationQuaternion(
        DirectX::XMLoadFloat4(&transform.m_rotation));
    const DirectX::XMMATRIX translation = DirectX::XMMatrixTranslation(
        transform.m_position.x,
        transform.m_position.y,
        transform.m_position.z);
    const DirectX::XMMATRIX worldMatrix = scaling * rotation * translation;

    constexpr std::array<DirectX::XMFLOAT3, 8> LOCAL_CORNERS{
        DirectX::XMFLOAT3{ -0.5f, -0.5f, -0.5f },
        DirectX::XMFLOAT3{  0.5f, -0.5f, -0.5f },
        DirectX::XMFLOAT3{  0.5f,  0.5f, -0.5f },
        DirectX::XMFLOAT3{ -0.5f,  0.5f, -0.5f },
        DirectX::XMFLOAT3{ -0.5f, -0.5f,  0.5f },
        DirectX::XMFLOAT3{  0.5f, -0.5f,  0.5f },
        DirectX::XMFLOAT3{  0.5f,  0.5f,  0.5f },
        DirectX::XMFLOAT3{ -0.5f,  0.5f,  0.5f }
    };
    constexpr std::array<std::array<std::size_t, 2>, 12> EDGES{
        std::array<std::size_t, 2>{ 0, 1 },
        std::array<std::size_t, 2>{ 1, 2 },
        std::array<std::size_t, 2>{ 2, 3 },
        std::array<std::size_t, 2>{ 3, 0 },
        std::array<std::size_t, 2>{ 4, 5 },
        std::array<std::size_t, 2>{ 5, 6 },
        std::array<std::size_t, 2>{ 6, 7 },
        std::array<std::size_t, 2>{ 7, 4 },
        std::array<std::size_t, 2>{ 0, 4 },
        std::array<std::size_t, 2>{ 1, 5 },
        std::array<std::size_t, 2>{ 2, 6 },
        std::array<std::size_t, 2>{ 3, 7 }
    };
    std::array<DirectX::XMFLOAT3, LOCAL_CORNERS.size()> worldCorners{};
    for (std::size_t index = 0; index < LOCAL_CORNERS.size(); ++index)
    {
        DirectX::XMStoreFloat3(
            &worldCorners[index],
            DirectX::XMVector3TransformCoord(
                DirectX::XMLoadFloat3(&LOCAL_CORNERS[index]),
                worldMatrix));
    }

    for (const auto& edge : EDGES)
    {
        Geometory::AddLine(
            worldCorners[edge[0]],
            SELECTION_OUTLINE_COLOR,
            worldCorners[edge[1]],
            SELECTION_OUTLINE_COLOR);
    }
    Geometory::DrawLines();
}
