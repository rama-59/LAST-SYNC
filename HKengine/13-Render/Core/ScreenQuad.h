#pragma once

#include <memory>

#include "MeshBuffer.h"
class PixelShader;
struct ID3D11ShaderResourceView;
class VertexShader;

/**
 * @brief オフスクリーン描画結果を画面全体へ合成する三角形を管理します。
 */
class ScreenQuad final
{
public:
    /**
     * @brief 画面合成用の頂点バッファと頂点シェーダーを初期化します。
     * @return 初期化に成功した場合はtrueを返します。
     */
    bool Initialize();

    /**
     * @brief 画面合成用のリソースを破棄します。
     */
    void Shutdown();

    /**
     * @brief 指定テクスチャを画面全体へ描画します。
     * @param[in] _sourceResource 合成元のSRVです。
     * @param[in] _pixelShader 合成に使うピクセルシェーダーです。
     * @return 描画に必要なリソースが揃っている場合はtrueを返します。
     */
    bool Draw(ID3D11ShaderResourceView* _sourceResource, PixelShader& _pixelShader, DEPTH_STATE _depth = DEPTH_DISABLE);

private:
    std::shared_ptr<VertexShader> m_vertexShader;
    std::unique_ptr<MeshBuffer> m_mesh;
};
