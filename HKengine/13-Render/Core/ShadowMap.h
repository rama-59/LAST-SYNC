#pragma once

#include <Windows.h>
#include <d3d11.h>

/**
 * @brief R32_TYPELESSの深度テクスチャ、DSV、SRVをまとめて管理します。
 */
class ShadowMap final
{
public:
    /** @brief ShadowMapを破棄します。 */
    ~ShadowMap();

    /**
     * @brief 指定解像度のシャドウマップを作成します。
     * @note 作成に失敗した場合は、現在のリソースと解像度を維持します。
     * @param[in] _resolution 一辺の解像度です。
     * @return 作成に成功した場合はtrueです。
     */
    bool Create(UINT _resolution);

    /** @brief シャドウマップを深度1.0でクリアします。 */
    void Clear();

    /** @brief 深度ステンシルビューを取得します。 @return DSVです。 */
    ID3D11DepthStencilView* GetDepthView() const;
    /** @brief シェーダーリソースビューを取得します。 @return SRVです。 */
    ID3D11ShaderResourceView* GetResource() const;
    /** @brief 一辺の解像度を取得します。 @return 解像度です。 */
    UINT GetResolution() const;

private:
    ID3D11Texture2D* m_texture = nullptr; //!< 深度テクスチャです。
    ID3D11DepthStencilView* m_depthView = nullptr; //!< D32_FLOATのDSVです。
    ID3D11ShaderResourceView* m_shaderResource = nullptr; //!< R32_FLOATのSRVです。
    UINT m_resolution = 0; //!< 一辺の解像度です。
};
