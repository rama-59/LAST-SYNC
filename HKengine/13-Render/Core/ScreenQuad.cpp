#include "ScreenQuad.h"

#include "10-Resource/ShaderLibrary.h"
#include "DirectX.h"
#include "MeshBuffer.h"
#include "Shader.h"

#include <DirectXMath.h>
#include <array>

namespace
{
    /**
     * @brief 画面合成用の頂点です。
     */
    struct ScreenVertex
    {
        DirectX::XMFLOAT3 m_position;
        DirectX::XMFLOAT2 m_texcoord;
    };
}

bool ScreenQuad::Initialize()
{
    m_vertexShader = std::static_pointer_cast<VertexShader>(
        ShaderLibrary::Load("VS/VS_Screen", SHADER_STAGE::VERTEX));
    if (!m_vertexShader)
    {
        return false;
    }

    constexpr std::array<ScreenVertex, 3> VERTICES{
        ScreenVertex{ DirectX::XMFLOAT3{ -1.0f, -1.0f, 0.0f }, DirectX::XMFLOAT2{ 0.0f, 1.0f } },
        ScreenVertex{ DirectX::XMFLOAT3{ -1.0f, 3.0f, 0.0f }, DirectX::XMFLOAT2{ 0.0f, -1.0f } },
        ScreenVertex{ DirectX::XMFLOAT3{ 3.0f, -1.0f, 0.0f }, DirectX::XMFLOAT2{ 2.0f, 1.0f } }
    };
    MeshBuffer::Description description{};
    description.m_pVtx = VERTICES.data();
    description.m_vtxSize = sizeof(ScreenVertex);
    description.m_vtxCount = static_cast<UINT>(VERTICES.size());
    description.m_isWrite = false;
    description.m_pIdx = nullptr;
    description.m_idxSize = 0;
    description.m_idxCount = 0;
    description.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    m_mesh = std::make_unique<MeshBuffer>(description);
    return m_mesh->GetVertexBuffer() != nullptr;
}

void ScreenQuad::Shutdown()
{
    m_mesh.reset();
    m_vertexShader.reset();
}

bool ScreenQuad::Draw(ID3D11ShaderResourceView* _sourceResource, PixelShader& _pixelShader, DEPTH_STATE _depth)
{
    if (_sourceResource == nullptr || !m_vertexShader || !m_mesh)
    {
        return false;
    }

    SetCullingMode(D3D11_CULL_NONE);
    SetDepthTest(_depth);
    SetBlendMode(BLEND_NONE);
    SetSamplerState(SAMPLER_LINEAR);

    m_vertexShader->Bind();
    _pixelShader.SetShaderResource(0, _sourceResource);
    _pixelShader.Bind();
    m_mesh->Draw();

    PixelShader::Unbind();
    VertexShader::Unbind();
    ID3D11ShaderResourceView* nullResource = nullptr;
    GetContext()->PSSetShaderResources(0, 1, &nullResource);
    return true;
}
