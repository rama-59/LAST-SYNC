#include "ModelShader.h"

#include <memory>

#include "02-Debug/Logger.h"
#include "Model.h"
#include "10-Resource/ShaderLibrary.h"
#include "13-Render/RenderView.h"
#include "ShadowConstants.h"
#include "SkinnedModelInstance.h"
#include "Shader.h"

namespace
{
    /**
     * @brief 頂点シェーダーへ渡す行列の定数バッファです。
     */
    struct MatrixBuffer
    {
        DirectX::XMFLOAT4X4 m_world; //!< 転置済みのワールド行列です。
        DirectX::XMFLOAT4X4 m_view; //!< 転置済みのビュー行列です。
        DirectX::XMFLOAT4X4 m_projection; //!< 転置済みの射影行列です。
    };

    /**
     * @brief 頂点シェーダーへ渡す色と光源の定数バッファです。
     */
    struct ParameterBuffer
    {
        DirectX::XMFLOAT4 m_color; //!< モデル全体に掛ける色です。
        DirectX::XMFLOAT4 m_light; //!< xyzが光の向き、wがライティング無効フラグです。
        DirectX::XMFLOAT4 m_lightColorIntensity; //!< xyzが光の色、wが光の強度です。
        DirectX::XMFLOAT4 m_ambientColorIntensity; //!< xyzが環境光色、wが環境光強度です。
        DirectX::XMFLOAT4 m_specular; //!< xがスペキュラべき乗、yが強度です。
        DirectX::XMFLOAT4 m_cameraPosition; //!< カメラのワールド座標です。
        ModelShader::SurfaceStyle m_style;
    };

    std::shared_ptr<VertexShader> g_vertexShaderStatic; //!< 静的モデル用頂点シェーダーです。
    std::shared_ptr<VertexShader> g_vertexShaderSkinned; //!< スキンモデル用頂点シェーダーです。
    std::shared_ptr<PixelShader> g_pixelShader; //!< 共有のピクセルシェーダーです。
    std::shared_ptr<VertexShader> g_shadowVertexShaderStatic; //!< 静的深度パス用頂点シェーダーです。
    std::shared_ptr<VertexShader> g_shadowVertexShaderSkinned; //!< スキン深度パス用頂点シェーダーです。
    SceneLighting g_sceneLighting; //!< 共有するシーンライティングです。
    DirectX::XMFLOAT3 g_cameraPosition{ 0.0f, 0.0f, 0.0f }; //!< 共有するカメラのワールド座標です。
    ShadowConstants g_shadowBuffer; //!< 共有するシャドウ情報です。
    ID3D11ShaderResourceView* g_shadowMap = nullptr; //!< 共有するシャドウマップSRVです。

    /**
     * @brief モデルの頂点シェーダーへ渡す行列定数を作成します。
     * @param[in] _transposedWorld 転置済みのワールド行列です。
     * @return 行列定数バッファの内容を返します。
     */
    MatrixBuffer CreateMatrixBuffer(const DirectX::XMFLOAT4X4& _transposedWorld)
    {
        MatrixBuffer matrixBuffer;
        matrixBuffer.m_world = _transposedWorld;
        matrixBuffer.m_view = RenderView::GetView();
        matrixBuffer.m_projection = RenderView::GetProjection();
        return matrixBuffer;
    }

    /**
     * @brief モデルのピクセルシェーダーへ渡す描画定数を作成します。
     * @param[in] _color モデル全体に掛ける色です。
     * @return 描画定数バッファの内容を返します。
     */
    ParameterBuffer CreateParameterBuffer(const DirectX::XMFLOAT4& _color, const ModelShader::SurfaceStyle& _style)
    {
        ParameterBuffer parameterBuffer;
        parameterBuffer.m_color = _color;
        parameterBuffer.m_style = _style;
        parameterBuffer.m_light = DirectX::XMFLOAT4(
            g_sceneLighting.m_direction.x,
            g_sceneLighting.m_direction.y,
            g_sceneLighting.m_direction.z,
            0.0f);
        parameterBuffer.m_lightColorIntensity = DirectX::XMFLOAT4(
            g_sceneLighting.m_color.x,
            g_sceneLighting.m_color.y,
            g_sceneLighting.m_color.z,
            g_sceneLighting.m_intensity);
        parameterBuffer.m_ambientColorIntensity = DirectX::XMFLOAT4(
            g_sceneLighting.m_ambientColor.x,
            g_sceneLighting.m_ambientColor.y,
            g_sceneLighting.m_ambientColor.z,
            g_sceneLighting.m_ambientIntensity);
        parameterBuffer.m_specular = DirectX::XMFLOAT4(
            g_sceneLighting.m_specularPower,
            g_sceneLighting.m_specularIntensity,
            static_cast<float>(g_sceneLighting.m_isShadowEnabled),
            0.0f);
        parameterBuffer.m_cameraPosition = DirectX::XMFLOAT4(
            g_cameraPosition.x,
            g_cameraPosition.y,
            g_cameraPosition.z,
            0.0f);
        return parameterBuffer;
    }

    /**
     * @brief 共有シェーダーを必要に応じて作成します。
     * @return 作成済みならtrueを返します。
     */
    bool EnsureShaders()
    {
        if (g_vertexShaderStatic && g_vertexShaderSkinned && g_pixelShader)
        {
            return true;
        }

        auto vertexShaderStatic = std::static_pointer_cast<VertexShader>(
            ShaderLibrary::Load("VS/VS_Model", SHADER_STAGE::VERTEX));
        if (!vertexShaderStatic)
        {
            Logger::Error("[ModelShader] Failed to compile the static vertex shader.");
            return false;
        }

        auto vertexShaderSkinned = std::static_pointer_cast<VertexShader>(
            ShaderLibrary::Load("VS/VS_ModelSkinned", SHADER_STAGE::VERTEX));
        if (!vertexShaderSkinned)
        {
            Logger::Error("[ModelShader] Failed to compile the skinned vertex shader.");
            return false;
        }

        auto pixelShader = std::static_pointer_cast<PixelShader>(
            ShaderLibrary::Load("PS/PS_Model", SHADER_STAGE::PIXEL));
        if (!pixelShader)
        {
            Logger::Error("[ModelShader] Failed to compile the pixel shader.");
            return false;
        }

        g_vertexShaderStatic = std::move(vertexShaderStatic);
        g_vertexShaderSkinned = std::move(vertexShaderSkinned);
        g_pixelShader = std::move(pixelShader);
        g_pixelShader->SetShaderResource(2, g_shadowMap);
        g_pixelShader->WriteBuffer(4, &g_shadowBuffer);

        return true;
    }

    /**
     * @brief 深度パス用頂点シェーダーを必要に応じて作成します。
     * @return 作成済みならtrueを返します。
     */
    bool EnsureShadowShaders()
    {
        if (g_shadowVertexShaderStatic && g_shadowVertexShaderSkinned)
        {
            return true;
        }

        auto vertexShaderStatic = std::static_pointer_cast<VertexShader>(
            ShaderLibrary::Load("VS/VS_ShadowDepth", SHADER_STAGE::VERTEX));
        auto vertexShaderSkinned = std::static_pointer_cast<VertexShader>(
            ShaderLibrary::Load("VS/VS_ShadowDepthSkinned", SHADER_STAGE::VERTEX));
        if (!vertexShaderStatic || !vertexShaderSkinned)
        {
            Logger::Error("[ModelShader] Failed to compile a shadow depth vertex shader.");
            return false;
        }

        g_shadowVertexShaderStatic = std::move(vertexShaderStatic);
        g_shadowVertexShaderSkinned = std::move(vertexShaderSkinned);
        return true;
    }
}

// 共有シェーダーをModelへ設定する関数
bool ModelShader::Bind(
    Model& _model,
    const DirectX::XMFLOAT4X4& _transposedWorld,
    const DirectX::XMFLOAT4& _color, const SurfaceStyle& _style)
{
    if (!EnsureShaders())
    {
        return false;
    }

    MatrixBuffer matrixBuffer = CreateMatrixBuffer(_transposedWorld);
    ParameterBuffer parameterBuffer = CreateParameterBuffer(_color, _style);

    // ライティングはピクセルシェーダーで行うため、b1は頂点シェーダーへ書きません。
    g_vertexShaderStatic->WriteBuffer(0, &matrixBuffer);
    g_pixelShader->WriteBuffer(1, &parameterBuffer);

    _model.SetVertexShader(g_vertexShaderStatic.get());
    _model.SetPixelShader(g_pixelShader.get());

    return true;
}

// スキン版シェーダーをModelへ設定する関数
bool ModelShader::BindSkinned(
    Model& _model,
    const DirectX::XMFLOAT4X4& _transposedWorld,
    const DirectX::XMFLOAT4& _color, const SurfaceStyle& _style)
{
    if (!EnsureShaders())
    {
        return false;
    }

    MatrixBuffer matrixBuffer = CreateMatrixBuffer(_transposedWorld);
    ParameterBuffer parameterBuffer = CreateParameterBuffer(_color, _style);
    // ライティングはピクセルシェーダーで行うため、b1は頂点シェーダーへ書きません。
    g_vertexShaderSkinned->WriteBuffer(0, &matrixBuffer);
    g_pixelShader->WriteBuffer(1, &parameterBuffer);
    _model.SetVertexShader(g_vertexShaderSkinned.get());
    _model.SetPixelShader(g_pixelShader.get());

    // この直後にper-instanceのb3を上書きできるよう先に共有シェーダーをbindします。
    g_vertexShaderSkinned->Bind();
    g_pixelShader->Bind();
    return true;
}

// シェーダーライブラリの再読み込み結果を共有シェーダーへ反映する関数
bool ModelShader::Reload()
{
    const std::shared_ptr<VertexShader> oldVertexShaderStatic = g_vertexShaderStatic;
    const std::shared_ptr<VertexShader> oldVertexShaderSkinned = g_vertexShaderSkinned;
    const std::shared_ptr<PixelShader> oldPixelShader = g_pixelShader;

    g_vertexShaderStatic.reset();
    g_vertexShaderSkinned.reset();
    g_pixelShader.reset();
    if (EnsureShaders())
    {
        return true;
    }

    g_vertexShaderStatic = oldVertexShaderStatic;
    g_vertexShaderSkinned = oldVertexShaderSkinned;
    g_pixelShader = oldPixelShader;
    return false;
}

// シーンライティングを共有シェーダーへ設定する関数
void ModelShader::SetSceneLighting(const SceneLighting& _lighting)
{
    g_sceneLighting = _lighting;
}

// カメラのワールド座標を共有シェーダーへ設定する関数
void ModelShader::SetCameraPosition(const DirectX::XMFLOAT3& _position)
{
    g_cameraPosition = _position;
}

// シャドウマップとライト空間行列を設定する関数
void ModelShader::SetShadowData(const ShadowConstants& _constants)
{
    g_shadowBuffer = _constants;
    if (g_pixelShader)
    {
        g_pixelShader->WriteBuffer(4, &g_shadowBuffer);
    }
}

// シャドウマップSRVを設定する関数
void ModelShader::SetShadowMap(ID3D11ShaderResourceView* _resource)
{
    g_shadowMap = _resource;
    if (g_pixelShader)
    {
        g_pixelShader->SetShaderResource(2, g_shadowMap);
    }
}

// 静的またはスキンモデルを深度専用シェーダーで描画する関数
bool ModelShader::DrawShadow(
    Model& _model,
    const DirectX::XMFLOAT4X4& _transposedWorld,
    const SkinnedModelInstance* _skin)
{
    if (!EnsureShadowShaders())
    {
        return false;
    }

    MatrixBuffer matrixBuffer = CreateMatrixBuffer(_transposedWorld);
    if (_skin != nullptr)
    {
        g_shadowVertexShaderSkinned->WriteBuffer(0, &matrixBuffer);
        // Bindはシェーダー自身の空バッファをb3へ設定するため、
        // ボーンパレットはBindの後に上書きする必要があります。
        g_shadowVertexShaderSkinned->Bind();
        if (!_skin->BindBoneBuffer())
        {
            return false;
        }
        _model.DrawShadowDepth(g_shadowVertexShaderSkinned.get(), false);
    }
    else
    {
        g_shadowVertexShaderStatic->WriteBuffer(0, &matrixBuffer);
        _model.DrawShadowDepth(g_shadowVertexShaderStatic.get());
    }
    return true;
}

// 共有シェーダーを破棄する関数
void ModelShader::Shutdown()
{
    g_pixelShader.reset();
    g_vertexShaderSkinned.reset();
    g_vertexShaderStatic.reset();
    g_shadowVertexShaderSkinned.reset();
    g_shadowVertexShaderStatic.reset();
    g_shadowMap = nullptr;
}
