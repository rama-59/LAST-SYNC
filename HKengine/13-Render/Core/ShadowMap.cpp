#include "ShadowMap.h"

#include "DirectX.h"

#include <wrl/client.h>

// シャドウマップが所有する描画リソースを解放する関数
ShadowMap::~ShadowMap()
{
    SAFE_RELEASE(m_shaderResource);
    SAFE_RELEASE(m_depthView);
    SAFE_RELEASE(m_texture);
}

// 指定解像度のシャドウマップを作成する関数
bool ShadowMap::Create(UINT _resolution)
{
    if (GetDevice() == nullptr || _resolution == 0)
    {
        return false;
    }

    // 全リソースの生成が成功するまで、現在描画中のシャドウマップを維持します。
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depthView;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shaderResource;
    D3D11_TEXTURE2D_DESC textureDescription{};
    textureDescription.Width = _resolution;
    textureDescription.Height = _resolution;
    textureDescription.MipLevels = 1;
    textureDescription.ArraySize = 1;
    textureDescription.Format = DXGI_FORMAT_R32_TYPELESS;
    textureDescription.SampleDesc.Count = 1;
    textureDescription.Usage = D3D11_USAGE_DEFAULT;
    textureDescription.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(GetDevice()->CreateTexture2D(&textureDescription, nullptr, texture.GetAddressOf())))
    {
        return false;
    }

    D3D11_DEPTH_STENCIL_VIEW_DESC depthDescription{};
    depthDescription.Format = DXGI_FORMAT_D32_FLOAT;
    depthDescription.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(GetDevice()->CreateDepthStencilView(
        texture.Get(), &depthDescription, depthView.GetAddressOf())))
    {
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC shaderResourceDescription{};
    shaderResourceDescription.Format = DXGI_FORMAT_R32_FLOAT;
    shaderResourceDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    shaderResourceDescription.Texture2D.MipLevels = 1;
    if (FAILED(GetDevice()->CreateShaderResourceView(
        texture.Get(), &shaderResourceDescription, shaderResource.GetAddressOf())))
    {
        return false;
    }

    SAFE_RELEASE(m_shaderResource);
    SAFE_RELEASE(m_depthView);
    SAFE_RELEASE(m_texture);
    m_texture = texture.Detach();
    m_depthView = depthView.Detach();
    m_shaderResource = shaderResource.Detach();
    m_resolution = _resolution;
    return true;
}

// シャドウマップを深度1.0でクリアする関数
void ShadowMap::Clear()
{
    if (GetContext() != nullptr && m_depthView != nullptr)
    {
        GetContext()->ClearDepthStencilView(m_depthView, D3D11_CLEAR_DEPTH, 1.0f, 0);
    }
}

// 深度ステンシルビューを取得する関数
ID3D11DepthStencilView* ShadowMap::GetDepthView() const
{
    return m_depthView;
}

// シェーダーリソースビューを取得する関数
ID3D11ShaderResourceView* ShadowMap::GetResource() const
{
    return m_shaderResource;
}

// 一辺の解像度を取得する関数
UINT ShadowMap::GetResolution() const
{
    return m_resolution;
}
