#pragma once

#include <DirectXMath.h>

#include "SceneLighting.h"
#include "ShadowConstants.h"

class Model;
class SkinnedModelInstance;
struct ID3D11ShaderResourceView;

/**
 * @brief Model描画用の共有シェーダーを管理する名前空間です。
 * @note 移植元のModel既定シェーダーは座標変換を行わない仮実装のため、
 *       ワールド・ビュー・射影変換とテクスチャ表示を行うシェーダーをここで用意します。
 */
namespace ModelShader
{
    // 通常描画は元の材質を使い、必要なモデルだけ輪郭色・面の被覆率を変更します。
    struct SurfaceStyle
    {
        DirectX::XMFLOAT4 accent{}; // 単色パスの表示色です。
        float coverage = 1.0f;
        float solid = 0.0f; // 1なら照明の影響を受けない単色です。
        float depthMask = 0.0f; // 1なら輪郭用の逆深度を出力します。
        float padding = 0.0f;
    };
    static_assert(sizeof(SurfaceStyle) == 32);

    /**
     * @brief 共有シェーダーをModelへ設定し、定数バッファを書き込みます。
     * @param[in,out] _model 設定対象のModelです。
     * @param[in] _transposedWorld 転置済みのワールド行列です。
     * @param[in] _color モデル全体に掛ける色です。
     * @return 設定に成功した場合はtrueを返します。
     */
    bool Bind(
        Model& _model,
        const DirectX::XMFLOAT4X4& _transposedWorld,
        const DirectX::XMFLOAT4& _color, const SurfaceStyle& _style = {});

    /**
     * @brief スキン版シェーダーと共通定数を設定します。
     * @param[in,out] _model 設定対象のModelです。
     * @param[in] _transposedWorld 転置済みワールド行列です。
     * @param[in] _color モデル全体に掛ける色です。
     * @return 設定に成功した場合はtrueです。
     */
    bool BindSkinned(
        Model& _model,
        const DirectX::XMFLOAT4X4& _transposedWorld,
        const DirectX::XMFLOAT4& _color, const SurfaceStyle& _style = {});

    /**
     * @brief シェーダーライブラリの再読み込み結果を共有シェーダーへ反映します。
     * @return 共有シェーダーの更新に成功した場合はtrueを返します。
     */
    bool Reload();

    /**
     * @brief シーンライティングを共有シェーダーへ設定します。
     * @param[in] _lighting 設定するシーンライティングです。
     */
    void SetSceneLighting(const SceneLighting& _lighting);

    /**
     * @brief カメラのワールド座標を共有シェーダーへ設定します。
     * @param[in] _position カメラのワールド座標です。
     */
    void SetCameraPosition(const DirectX::XMFLOAT3& _position);

    /**
     * @brief シャドウマップとライト空間行列を共有シェーダーへ設定します。
     * @param[in] _constants シャドウ適用へ渡す定数です。
     */
    void SetShadowData(const ShadowConstants& _constants);

    /**
     * @brief シャドウマップSRVを共有ピクセルシェーダーへ設定します。
     * @param[in] _resource 設定するシャドウマップSRVです。nullptrなら解除します。
     */
    void SetShadowMap(ID3D11ShaderResourceView* _resource);

    /**
     * @brief 静的またはスキンモデルを深度専用シェーダーで描画します。
     * @param[in] _model 描画対象のModelです。
     * @param[in] _transposedWorld 転置済みワールド行列です。
     * @param[in] _skin スキン状態です。nullptrなら静的モデルとして描画します。
     * @return 描画に必要なシェーダーを準備できた場合はtrueです。
     */
    bool DrawShadow(
        Model& _model,
        const DirectX::XMFLOAT4X4& _transposedWorld,
        const SkinnedModelInstance* _skin);

    /**
     * @brief 共有シェーダーを破棄します。
     * @note 描画デバイスを破棄する前に呼び出す必要があります。
     */
    void Shutdown();
}
