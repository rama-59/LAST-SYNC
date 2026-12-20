#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <Windows.h>
#include <memory>
#include <functional>
#include <span>

#include <DirectXMath.h>

#include "03-Math/Vector.h"
#include "Camera/SceneCamera.h"
#include "Core/PostProcess.h"
#include "Core/SceneLighting.h"
#include "Core/ScreenQuad.h"
#include "Core/ShadowMap.h"
#include "Core/ShadowMath.h"
#include "Core/Texture.h"

class GameWorld;
class GameObject;
class RendererComponent;
class ModelRendererComponent;
struct ID3D11ShaderResourceView;

/**
 * @brief シャドウマップの描画とデバッグに使う設定です。
 */
struct ShadowSettings
{
    UINT m_resolution = 2048; //!< シャドウマップの一辺の解像度です。
    float m_extent = 60.0f; //!< 正射影範囲の一辺です。
    float m_constantBias = 0.0015f; //!< シャドウ比較時の定数バイアスです。
    float m_normalOffset = 0.02f; //!< 法線方向の深度オフセットです。
    int m_depthBias = 1000; //!< ラスタライザーの定数深度バイアスです。
    float m_slopeScaledDepthBias = 1.5f; //!< ラスタライザーの傾斜深度バイアスです。
    bool m_isFrustumVisible = false; //!< ライト錐台を表示する場合はtrueです。
};

/**
 * @brief DirectX11の描画デバイスとGameWorldの描画を管理するクラスです。
 * @note デバイスとスワップチェーンはこのクラスが所有し、DebugGuiSystemなど他のシステムは
 *       GetDevice/GetContextで借りて使います。
 */
class RenderSystem
{
public:
    /**
     * @brief RenderSystemを生成します。
     */
    RenderSystem() = default;

    /**
     * @brief RenderSystemを破棄します。
     */
    ~RenderSystem();

    /**
     * @brief 描画デバイスと描画対象を初期化します。
     * @param[in] _hwnd 描画対象のWin32ウィンドウハンドルです。
     * @param[in] _clientWidth クライアント領域の幅です。
     * @param[in] _clientHeight クライアント領域の高さです。
     * @return 初期化に成功した場合はtrueを返します。
     */
    bool Initialize(HWND _hwnd, int _clientWidth, int _clientHeight);

    /**
     * @brief 描画デバイスと描画対象を破棄します。
     */
    void Shutdown();

    /**
     * @brief 現在のクライアント領域へ描画対象を合わせ、フレームの描画を開始します。
     * @param[in] _clientWidth 現在のクライアント領域の幅です。
     * @param[in] _clientHeight 現在のクライアント領域の高さです。
     * @return 描画を開始できた場合はtrueを返します。
     */
    bool BeginFrame(int _clientWidth, int _clientHeight);

    // trueなら呼び出し側が描画または除外を決定済みです。falseなら通常描画を使用します。
    using DrawOverride = std::function<bool(const GameObject&, const RendererComponent&)>;

    /**
     * @brief GameWorld内のRendererComponentを描画します。
     * @param[in] _world 描画対象のGameWorldです。
     * @param[in] _override 個別の材質で描画する場合のコールバックです。
     */
    void DrawWorld(const GameWorld& _world, const DrawOverride& _override = {});
    /** @brief 深度テストを通ったモデル群の外側へ、画面上で一定幅の輪郭を描きます。 */
    void DrawModelOutlines(std::span<const ModelRendererComponent* const> _models);

    /**
     * @brief オフスクリーンへ描画したシーンをバックバッファへ合成します。
     */
    void ResolveSceneToBackBuffer();

    /**
     * @brief ポストプロセス設定を取得します。
     * @return ポストプロセス設定への参照を返します。
     */
    PostProcess& GetPostProcess();

    /**
     * @brief GameWorldをライト視点の深度パスへ描画します。
     * @param[in] _world 描画対象のGameWorldです。
     */
    void RenderShadowDepth(const GameWorld& _world);

    /**
     * @brief 現在のシャドウマップSRVを取得します。
     * @return デバッグ表示や後段シェーダーで使うSRVです。
     */
    ID3D11ShaderResourceView* GetShadowMapResource() const;

    /**
     * @brief 現在のシャドウマップ解像度を取得します。
     * @return 一辺の解像度です。
     */
    UINT GetShadowMapResolution() const;

    /**
     * @brief シャドウマップのデバッグ設定を取得します。
     * @return シャドウ設定への参照を返します。
     */
    ShadowSettings& GetShadowSettings();

#ifdef _DEBUG
    /**
     * @brief GameWorld内の有効な3D Colliderをワイヤーフレームで描画します。
     * @param[in] _world 描画対象のGameWorldです。
     */
    void DrawColliderDebug(const GameWorld& _world);

    /**
     * @brief ライト錐台をワイヤーフレームで描画します。
     */
    void DrawShadowFrustum();
#endif

    /**
     * @brief グリッド状の補助線を描画します。
     * @param[in] _halfLineCount 原点から片側へ引く線の本数です。
     * @param[in] _interval 線の間隔です。
     */
    void DrawGrid(int _halfLineCount = 10, float _interval = 1.0f);
    // サーバーから受信した同期開始範囲と退出範囲を色分けして表示します。
    void DrawInterestRange(const Vector3& _center, float _radius, float _hysteresis);

    /**
     * @brief フレームの描画を終了し、画面へ表示します。
     */
    void EndFrame();

    /**
     * @brief シーン全体のライティング設定を置き換えます。
     * @param[in] _lighting 設定するライティングです。
     */
    void SetSceneLighting(const SceneLighting& _lighting);

    /**
     * @brief シーン全体のライティング設定を取得します。
     * @return ライティング設定への参照を返します。
     */
    SceneLighting& GetSceneLighting();

    /**
     * @brief シーン全体のライティング設定を読み取り専用で取得します。
     * @return ライティング設定への読み取り専用参照を返します。
     */
    const SceneLighting& GetSceneLighting() const;

    /**
     * @brief カメラを取得します。
     * @return SceneCameraへの参照を返します。
     */
    SceneCamera& GetCamera();

    /**
     * @brief カメラを読み取り専用で取得します。
     * @return SceneCameraへの読み取り専用参照を返します。
     */
    const SceneCamera& GetCamera() const;

    /**
     * @brief 初期化済みかを確認します。
     * @return 初期化済みならtrueを返します。
     */
    bool IsInitialized() const;

private:
    /**
     * @brief ウィンドウサイズ変更時にバックバッファと深度バッファを再生成します。
     * @param[in] _clientWidth 新しいクライアント領域の幅です。
     * @param[in] _clientHeight 新しいクライアント領域の高さです。
     * @return 描画対象を新しいサイズへ更新できた場合はtrueを返します。
     */
    bool ResizeRenderTargets(int _clientWidth, int _clientHeight);

    /**
     * @brief 初期化済みまたは初期化途中の描画資源とDirectXデバイスを解放します。
     * @note Shutdownと初期化失敗時の後始末で同じ解放順を使います。
     */
    void ReleaseResources();

    /**
     * @brief カメラ前方の注視点を中心に、平行光源の影用ビュー・射影行列を求めます。
     * @return 影描画とデバッグ表示で共有する行列です。
     */
    ShadowMath::Matrices BuildShadowMatrices();

    std::unique_ptr<RenderTarget> m_renderTarget; //!< 画面のレンダーターゲットです。
    std::unique_ptr<RenderTarget> m_sceneRenderTarget; //!< シーン描画用のオフスクリーンターゲットです。
    std::unique_ptr<RenderTarget> m_outlineMask;
    std::shared_ptr<PixelShader> m_outlineShader;
    std::unique_ptr<DepthStencil> m_depthStencil; //!< 深度ステンシルバッファです。
    std::unique_ptr<ShadowMap> m_shadowMap; //!< ライト視点のシャドウマップです。
    std::unique_ptr<ScreenQuad> m_screenQuad; //!< シーン合成用の画面全体三角形です。
    PostProcess m_postProcess; //!< シーン合成時のポストプロセス設定です。
    SceneCamera m_camera; //!< 描画に使うカメラです。
    SceneLighting m_sceneLighting; //!< シーン全体のライティング設定です。
    ShadowSettings m_shadowSettings; //!< シャドウマップの設定です。
    float m_clearColor[4] = { 0.1f, 0.2f, 0.3f, 1.0f }; //!< 画面のクリア色です。
    int m_clientWidth = 0; //!< クライアント領域の幅です。
    int m_clientHeight = 0; //!< クライアント領域の高さです。
    bool m_isComInitialized = false; //!< このRenderSystemがCOM初期化を取得した場合はtrueです。
    bool m_isInitialized = false; //!< 初期化済みならtrueです。
};
