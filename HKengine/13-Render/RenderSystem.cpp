#include "RenderSystem.h"

#include "02-Debug/Logger.h"
#include "10-Resource/ModelCache.h"
#include "10-Resource/ShaderLibrary.h"
#include "10-Resource/TextureCache.h"
#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"
#include "11-Component/02-Renderer/RendererComponent.h"
#include "Core/DirectX.h"
#include "Core/Shader.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"
#include "Core/Geometory.h"
#include "Core/ModelShader.h"
#include "Core/ScreenQuad.h"
#include "Core/ShadowMap.h"
#include "Core/ShadowMath.h"
#include "Core/Texture.h"
#include "RenderView.h"

#include <objbase.h>
#include <DirectXCollision.h>
#include <array>
#include <cmath>

namespace
{
    using ClipPlanes = std::array<DirectX::XMVECTOR, 4>;

    // 転置済みの描画行列から、クリップ領域の内側を向く左右上下のワールド平面を作ります。
    ClipPlanes BuildClipPlanes(const DirectX::XMFLOAT4X4& _view, const DirectX::XMFLOAT4X4& _projection)
    {
        using namespace DirectX;
        const XMMATRIX clip = XMLoadFloat4x4(&_projection) * XMLoadFloat4x4(&_view);
        // 通常・影ともラスタライザーの深度クリップは無効なので、前後の面では除外しません。
        ClipPlanes planes{ clip.r[3] + clip.r[0], clip.r[3] - clip.r[0],
                           clip.r[3] + clip.r[1], clip.r[3] - clip.r[1] };
        for (XMVECTOR& plane : planes)
        {
            plane = XMPlaneNormalize(plane);
            // 境界に接する箱は残し、CPU と GPU の変換精度差によるちらつきを避けます。
            plane = XMVectorAdd(plane, XMVectorSet(0.0f, 0.0f, 0.0f, 0.001f));
        }
        return planes;
    }

    // 静的な箱がいずれかの平面の完全な外側にある場合だけ描画を省きます。
    bool IsOutsideClipPlanes(const RendererComponent& _renderer, const ClipPlanes& _planes)
    {
        const auto* bounds = _renderer.GetStaticDrawBounds();
        if (!bounds) return false;
        for (const auto& plane : _planes)
        {
            if (bounds->Intersects(plane) == DirectX::BACK) return true;
        }
        return false;
    }
}

#ifdef _DEBUG

#include "11-Component/01-Collider/Collider3DComponent.h"
#include "11-Component/01-Collider/01-Plane/PlaneCollider3DComponent.h"
#include "11-Component/01-Collider/02-Cube/CubeCollider3DComponent.h"
#include "11-Component/01-Collider/03-Sphere/SphereCollider3DComponent.h"
#include "11-Component/01-Collider/04-Capsule/CapsuleCollider3DComponent.h"
#include "11-Component/01-Collider/05-Cylinder/CylinderCollider3DComponent.h"

namespace
{
    constexpr int DEBUG_CIRCLE_SEGMENTS = 32;
    constexpr float PI = 3.14159265358979323846f;
    constexpr float DEBUG_PLANE_HALF_SIZE = 5.0f;
    const Vector3 DEBUG_AXIS_X{ 1.0f, 0.0f, 0.0f };
    const Vector3 DEBUG_AXIS_Y{ 0.0f, 1.0f, 0.0f };
    const Vector3 DEBUG_AXIS_Z{ 0.0f, 0.0f, 1.0f };

    /**
     * @brief CollisionLayerに対応するデバッグ線色を取得します。
     * @param[in] _layer 色を取得するCollisionLayerです。
     * @return レイヤーに対応するRGBA色を返します。
     */
    DirectX::XMFLOAT4 GetColliderDebugColor(COLLISION_LAYER _layer)
    {
        static const std::array<DirectX::XMFLOAT4, static_cast<std::size_t>(COLLISION_LAYER::COUNT)> colors{{
            { 1.0f, 1.0f, 1.0f, 1.0f },
            { 0.0f, 1.0f, 1.0f, 1.0f },
            { 1.0f, 0.2f, 0.2f, 1.0f },
            { 0.2f, 0.5f, 1.0f, 1.0f },
            { 1.0f, 0.5f, 0.0f, 1.0f },
            { 0.3f, 1.0f, 0.3f, 1.0f },
            { 1.0f, 0.2f, 1.0f, 1.0f },
            { 1.0f, 1.0f, 1.0f, 1.0f }
        }};
        const std::size_t index = static_cast<std::size_t>(_layer);
        if (index < colors.size())
        {
            return colors[index];
        }
        return colors[0];
    }

    /**
     * @brief 2点間のデバッグ線を描画キューへ追加します。
     * @param[in] _start 線の始点です。
     * @param[in] _end 線の終点です。
     * @param[in] _color 線のRGBA色です。
     */
    void AddColliderDebugLine(
        const Vector3& _start,
        const Vector3& _end,
        const DirectX::XMFLOAT4& _color)
    {
        Geometory::AddLine(_start, _color, _end, _color);
    }

    /**
     * @brief 指定平面上の円をデバッグ線へ追加します。
     * @param[in] _center 円の中心です。
     * @param[in] _radius 円の半径です。
     * @param[in] _axisA 円を構成する1つ目の単位軸です。
     * @param[in] _axisB 円を構成する2つ目の単位軸です。
     * @param[in] _color 線のRGBA色です。
     */
    void AddDebugCircle(
        const Vector3& _center,
        float _radius,
        const Vector3& _axisA,
        const Vector3& _axisB,
        const DirectX::XMFLOAT4& _color)
    {
        for (int segment = 0; segment < DEBUG_CIRCLE_SEGMENTS; ++segment)
        {
            const float startAngle = 2.0f * PI * static_cast<float>(segment)
                / static_cast<float>(DEBUG_CIRCLE_SEGMENTS);
            const float endAngle = 2.0f * PI * static_cast<float>(segment + 1)
                / static_cast<float>(DEBUG_CIRCLE_SEGMENTS);
            const Vector3 start = _center
                + _axisA * (std::cos(startAngle) * _radius)
                + _axisB * (std::sin(startAngle) * _radius);
            const Vector3 end = _center
                + _axisA * (std::cos(endAngle) * _radius)
                + _axisB * (std::sin(endAngle) * _radius);
            AddColliderDebugLine(start, end, _color);
        }
    }

    /**
     * @brief 指定平面上の半円をデバッグ線へ追加します。
     * @param[in] _center 半円の基準中心です。
     * @param[in] _radius 半円の半径です。
     * @param[in] _horizontalAxis 半円の横方向単位軸です。
     * @param[in] _verticalSign 上側なら1、下側なら-1です。
     * @param[in] _color 線のRGBA色です。
     */
    void AddDebugHemisphereArc(
        const Vector3& _center,
        float _radius,
        const Vector3& _horizontalAxis,
        float _verticalSign,
        const DirectX::XMFLOAT4& _color)
    {
        constexpr int ARC_SEGMENTS = DEBUG_CIRCLE_SEGMENTS / 2;
        const Vector3 upAxis{ 0.0f, _verticalSign, 0.0f };
        for (int segment = 0; segment < ARC_SEGMENTS; ++segment)
        {
            const float startAngle = PI * static_cast<float>(segment)
                / static_cast<float>(ARC_SEGMENTS);
            const float endAngle = PI * static_cast<float>(segment + 1)
                / static_cast<float>(ARC_SEGMENTS);
            const Vector3 start = _center
                + _horizontalAxis * (std::cos(startAngle) * _radius)
                + upAxis * (std::sin(startAngle) * _radius);
            const Vector3 end = _center
                + _horizontalAxis * (std::cos(endAngle) * _radius)
                + upAxis * (std::sin(endAngle) * _radius);
            AddColliderDebugLine(start, end, _color);
        }
    }

    /**
     * @brief Cube Colliderの実半サイズをワイヤーフレームへ追加します。
     * @param[in] _collider 描画するCube Colliderです。
     * @param[in] _transform ワイヤーフレームの描画位置に使うTransformです。
     * @param[in] _color 線のRGBA色です。
     */
    void AddCubeColliderDebug(
        const CubeCollider3DComponent& _collider,
        const Transform& _transform,
        const DirectX::XMFLOAT4& _color)
    {
        const Vector3& halfExtents = _collider.GetHalfExtents();
        const Vector3& center = _transform.m_position;
        const std::array<Vector3, 8> corners{
            center + Vector3{ -halfExtents.x, -halfExtents.y, -halfExtents.z },
            center + Vector3{ halfExtents.x, -halfExtents.y, -halfExtents.z },
            center + Vector3{ halfExtents.x, halfExtents.y, -halfExtents.z },
            center + Vector3{ -halfExtents.x, halfExtents.y, -halfExtents.z },
            center + Vector3{ -halfExtents.x, -halfExtents.y, halfExtents.z },
            center + Vector3{ halfExtents.x, -halfExtents.y, halfExtents.z },
            center + Vector3{ halfExtents.x, halfExtents.y, halfExtents.z },
            center + Vector3{ -halfExtents.x, halfExtents.y, halfExtents.z }
        };
        constexpr std::array<std::array<int, 2>, 12> EDGES{
            std::array<int, 2>{ 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 },
            { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
            { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
        };

        for (const auto& edge : EDGES)
        {
            AddColliderDebugLine(corners[edge[0]], corners[edge[1]], _color);
        }
    }

    /**
     * @brief Sphere Colliderをワイヤーフレームへ追加します。
     * @param[in] _collider 描画するSphere Colliderです。
     * @param[in] _color 線のRGBA色です。
     */
    void AddSphereColliderDebug(
        const SphereCollider3DComponent& _collider,
        const DirectX::XMFLOAT4& _color)
    {
        const Vector3& center = _collider.GetOwner()->GetTransform().m_position;
        const float radius = _collider.GetRadius();
        AddDebugCircle(center, radius, DEBUG_AXIS_X, DEBUG_AXIS_Y, _color);
        AddDebugCircle(center, radius, DEBUG_AXIS_X, DEBUG_AXIS_Z, _color);
        AddDebugCircle(center, radius, DEBUG_AXIS_Y, DEBUG_AXIS_Z, _color);
    }

    /**
     * @brief Cylinder Colliderをワイヤーフレームへ追加します。
     * @param[in] _collider 描画するCylinder Colliderです。
     * @param[in] _color 線のRGBA色です。
     */
    void AddCylinderColliderDebug(
        const CylinderCollider3DComponent& _collider,
        const DirectX::XMFLOAT4& _color)
    {
        const Vector3& center = _collider.GetOwner()->GetTransform().m_position;
        const float radius = _collider.GetRadius();
        const float halfHeight = _collider.GetHalfHeight();
        const Vector3 bottomCenter = center - DEBUG_AXIS_Y * halfHeight;
        const Vector3 topCenter = center + DEBUG_AXIS_Y * halfHeight;
        AddDebugCircle(bottomCenter, radius, DEBUG_AXIS_X, DEBUG_AXIS_Z, _color);
        AddDebugCircle(topCenter, radius, DEBUG_AXIS_X, DEBUG_AXIS_Z, _color);

        const std::array<Vector3, 4> SIDE_DIRECTIONS{
            DEBUG_AXIS_X, DEBUG_AXIS_Z, -DEBUG_AXIS_X, -DEBUG_AXIS_Z
        };
        for (const Vector3& direction : SIDE_DIRECTIONS)
        {
            AddColliderDebugLine(
                bottomCenter + direction * radius,
                topCenter + direction * radius,
                _color);
        }
    }

    /**
     * @brief Capsule Colliderをワイヤーフレームへ追加します。
     * @param[in] _collider 描画するCapsule Colliderです。
     * @param[in] _color 線のRGBA色です。
     */
    void AddCapsuleColliderDebug(
        const CapsuleCollider3DComponent& _collider,
        const DirectX::XMFLOAT4& _color)
    {
        const Vector3& center = _collider.GetOwner()->GetTransform().m_position;
        const float radius = _collider.GetRadius();
        const float segmentHalfLength = _collider.GetSegmentHalfLength();
        const Vector3 bottomCenter = center - DEBUG_AXIS_Y * segmentHalfLength;
        const Vector3 topCenter = center + DEBUG_AXIS_Y * segmentHalfLength;
        AddDebugCircle(bottomCenter, radius, DEBUG_AXIS_X, DEBUG_AXIS_Z, _color);
        AddDebugCircle(topCenter, radius, DEBUG_AXIS_X, DEBUG_AXIS_Z, _color);

        const std::array<Vector3, 4> SIDE_DIRECTIONS{
            DEBUG_AXIS_X, DEBUG_AXIS_Z, -DEBUG_AXIS_X, -DEBUG_AXIS_Z
        };
        for (const Vector3& direction : SIDE_DIRECTIONS)
        {
            AddColliderDebugLine(
                bottomCenter + direction * radius,
                topCenter + direction * radius,
                _color);
        }

        AddDebugHemisphereArc(topCenter, radius, DEBUG_AXIS_X, 1.0f, _color);
        AddDebugHemisphereArc(topCenter, radius, DEBUG_AXIS_Z, 1.0f, _color);
        AddDebugHemisphereArc(bottomCenter, radius, DEBUG_AXIS_X, -1.0f, _color);
        AddDebugHemisphereArc(bottomCenter, radius, DEBUG_AXIS_Z, -1.0f, _color);
    }

    /**
     * @brief 2つのベクトルの外積を計算します。
     * @param[in] _left 左辺のベクトルです。
     * @param[in] _right 右辺のベクトルです。
     * @return 外積ベクトルを返します。
     */
    Vector3 CrossVector(const Vector3& _left, const Vector3& _right)
    {
        return Vector3{
            _left.y * _right.z - _left.z * _right.y,
            _left.z * _right.x - _left.x * _right.z,
            _left.x * _right.y - _left.y * _right.x
        };
    }

    /**
     * @brief Plane Colliderを有限の格子ワイヤーフレームへ追加します。
     * @param[in] _collider 描画するPlane Colliderです。
     * @param[in] _color 線のRGBA色です。
     */
    void AddPlaneColliderDebug(
        const PlaneCollider3DComponent& _collider,
        const DirectX::XMFLOAT4& _color)
    {
        Vector3 normal = _collider.GetNormal();
        if (normal.LengthSquared() <= 0.000001f)
        {
            return;
        }

        normal.Normalize();
        // 法線とほぼ平行な軸を避け、外積から接線を求められるようにします。
        Vector3 reference = DEBUG_AXIS_X;
        if (std::fabs(normal.y) < 0.99f)
        {
            reference = DEBUG_AXIS_Y;
        }
        Vector3 tangent = CrossVector(reference, normal);
        tangent.Normalize();
        Vector3 bitangent = CrossVector(normal, tangent);
        bitangent.Normalize();
        const Vector3 center = normal * _collider.GetDistance();
        const Vector3 tangentOffset = tangent * DEBUG_PLANE_HALF_SIZE;
        const Vector3 bitangentOffset = bitangent * DEBUG_PLANE_HALF_SIZE;
        const std::array<Vector3, 4> corners{
            center - tangentOffset - bitangentOffset,
            center + tangentOffset - bitangentOffset,
            center + tangentOffset + bitangentOffset,
            center - tangentOffset + bitangentOffset
        };

        for (int edge = 0; edge < 4; ++edge)
        {
            AddColliderDebugLine(corners[edge], corners[(edge + 1) % 4], _color);
        }
        AddColliderDebugLine(center - tangentOffset, center + tangentOffset, _color);
        AddColliderDebugLine(center - bitangentOffset, center + bitangentOffset, _color);
    }
}
#endif

RenderSystem::~RenderSystem()
{
    Shutdown();
}

// 描画デバイスと描画対象を初期化する関数
bool RenderSystem::Initialize(HWND _hwnd, int _clientWidth, int _clientHeight)
{
    if (m_isInitialized)
    {
        return true;
    }

    if (_hwnd == nullptr || _clientWidth <= 0 || _clientHeight <= 0)
    {
        Logger::Error("[RenderSystem] Invalid window handle or client size.");
        return false;
    }

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE)
    {
        Logger::Error("[RenderSystem] Failed to initialize COM.");
        return false;
    }
    m_isComInitialized = SUCCEEDED(comResult);

    if (FAILED(InitDirectX(
        _hwnd,
        static_cast<UINT>(_clientWidth),
        static_cast<UINT>(_clientHeight),
        false)))
    {
        Logger::Error("[RenderSystem] Failed to initialize DirectX.");
        if (m_isComInitialized)
        {
            CoUninitialize();
            m_isComInitialized = false;
        }
        return false;
    }

    Geometory::Init();

    // 生成した資源はすぐメンバーへ移し、途中失敗でもShutdownと同じ逆順解放で後始末します。
    m_renderTarget = std::make_unique<RenderTarget>();
    if (FAILED(m_renderTarget->CreateFromScreen()))
    {
        Logger::Error("[RenderSystem] Failed to create the render target.");
        ReleaseResources();
        return false;
    }

    m_depthStencil = std::make_unique<DepthStencil>();
    if (FAILED(m_depthStencil->Create(
        static_cast<UINT>(_clientWidth),
        static_cast<UINT>(_clientHeight),
        false)))
    {
        Logger::Error("[RenderSystem] Failed to create the depth stencil.");
        ReleaseResources();
        return false;
    }

    m_sceneRenderTarget = std::make_unique<RenderTarget>();
    if (FAILED(m_sceneRenderTarget->Create(
        DXGI_FORMAT_R8G8B8A8_UNORM,
        static_cast<UINT>(_clientWidth),
        static_cast<UINT>(_clientHeight))))
    {
        Logger::Error("[RenderSystem] Failed to create the offscreen render target.");
        ReleaseResources();
        return false;
    }

    m_screenQuad = std::make_unique<ScreenQuad>();
    if (!m_screenQuad->Initialize())
    {
        Logger::Error("[RenderSystem] Failed to initialize the screen quad.");
        ReleaseResources();
        return false;
    }

    if (!m_postProcess.Initialize())
    {
        Logger::Error("[RenderSystem] Failed to initialize post process shaders.");
        ReleaseResources();
        return false;
    }

    m_shadowMap = std::make_unique<ShadowMap>();
    if (!m_shadowMap->Create(m_shadowSettings.m_resolution))
    {
        Logger::Error("[RenderSystem] Failed to create the shadow map.");
        ReleaseResources();
        return false;
    }

    m_clientWidth = _clientWidth;
    m_clientHeight = _clientHeight;

    m_camera.SetAspect(_clientWidth, _clientHeight);
    m_camera.SetTarget(DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f));
    m_isInitialized = true;

    Logger::Info(
        "[RenderSystem] Initialized. Size = "
        + std::to_string(_clientWidth)
        + 'x'
        + std::to_string(_clientHeight));

    return true;
}

// 描画デバイスと描画対象を破棄する関数
void RenderSystem::Shutdown()
{
    if (!m_isInitialized)
    {
        return;
    }

    ReleaseResources();
}

// 初期化済みまたは初期化途中の描画資源を、DirectXデバイスより先に逆順で解放する関数
void RenderSystem::ReleaseResources()
{
    ModelCache::Clear();
    TextureCache::Clear();
    ModelShader::Shutdown();
    m_postProcess.Shutdown();
    if (m_screenQuad)
    {
        m_screenQuad->Shutdown();
    }
    m_outlineShader.reset();
    m_outlineMask.reset();
    m_screenQuad.reset();
    m_shadowMap.reset();
    m_depthStencil.reset();
    m_sceneRenderTarget.reset();
    m_renderTarget.reset();
    Geometory::Uninit();
    // キャッシュ済みシェーダーはDirectXデバイスより先に解放する必要があります。
    ShaderLibrary::Clear();
    UninitDirectX();

    if (m_isComInitialized)
    {
        CoUninitialize();
        m_isComInitialized = false;
    }

    m_isInitialized = false;
}

/**
 * @brief ウィンドウサイズ変更時にバックバッファと深度バッファを再生成します。
 * @param[in] _clientWidth 新しいクライアント領域の幅です。
 * @param[in] _clientHeight 新しいクライアント領域の高さです。
 * @return 描画対象を新しいサイズへ更新できた場合はtrueを返します。
 */
bool RenderSystem::ResizeRenderTargets(int _clientWidth, int _clientHeight)
{
    if (_clientWidth <= 0 || _clientHeight <= 0)
    {
        return false;
    }

    if (_clientWidth == m_clientWidth
        && _clientHeight == m_clientHeight
        && m_renderTarget
        && m_sceneRenderTarget
        && m_depthStencil)
    {
        return true;
    }

    // ResizeBuffersの前に、バックバッファへの参照をすべて解放します。
    GetContext()->OMSetRenderTargets(0, nullptr, nullptr);
    m_depthStencil.reset();
    m_sceneRenderTarget.reset();
    m_renderTarget.reset();

    const HRESULT resizeResult = GetSwapChain()->ResizeBuffers(
        0,
        static_cast<UINT>(_clientWidth),
        static_cast<UINT>(_clientHeight),
        DXGI_FORMAT_UNKNOWN,
        0);
    if (FAILED(resizeResult))
    {
        Logger::Error("[RenderSystem] Failed to resize the swap chain.");
        return false;
    }

    auto renderTarget = std::make_unique<RenderTarget>();
    if (FAILED(renderTarget->CreateFromScreen()))
    {
        Logger::Error("[RenderSystem] Failed to recreate the render target.");
        return false;
    }

    auto depthStencil = std::make_unique<DepthStencil>();
    if (FAILED(depthStencil->Create(
        static_cast<UINT>(_clientWidth),
        static_cast<UINT>(_clientHeight),
        false)))
    {
        Logger::Error("[RenderSystem] Failed to recreate the depth stencil.");
        return false;
    }

    auto sceneRenderTarget = std::make_unique<RenderTarget>();
    if (FAILED(sceneRenderTarget->Create(
        DXGI_FORMAT_R8G8B8A8_UNORM,
        static_cast<UINT>(_clientWidth),
        static_cast<UINT>(_clientHeight))))
    {
        Logger::Error("[RenderSystem] Failed to recreate the offscreen render target.");
        return false;
    }

    m_renderTarget = std::move(renderTarget);
    m_sceneRenderTarget = std::move(sceneRenderTarget);
    m_depthStencil = std::move(depthStencil);
    m_clientWidth = _clientWidth;
    m_clientHeight = _clientHeight;
    m_camera.SetAspect(_clientWidth, _clientHeight);

    Logger::Info(
        "[RenderSystem] Resized. Size = "
        + std::to_string(_clientWidth)
        + 'x'
        + std::to_string(_clientHeight));
    return true;
}

/**
 * @brief 現在のクライアント領域へ描画対象を合わせ、フレームの描画を開始します。
 * @param[in] _clientWidth 現在のクライアント領域の幅です。
 * @param[in] _clientHeight 現在のクライアント領域の高さです。
 * @return 描画を開始できた場合はtrueを返します。
 */
bool RenderSystem::BeginFrame(int _clientWidth, int _clientHeight)
{
    if (!m_isInitialized)
    {
        return false;
    }
    if (!ResizeRenderTargets(_clientWidth, _clientHeight))
    {
        return false;
    }

    // ImGuiなど他システムが描画ステートを変更するため、毎フレーム設定し直します。
    RenderTarget* renderTargetPointer = m_sceneRenderTarget.get();
    SetRenderTargets(1, &renderTargetPointer, m_depthStencil.get());
    // Geometoryのメッシュは移植元がカリング無効で描く前提のため、面が欠けないようNONEにします。
    SetCullingMode(D3D11_CULL_NONE);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
    // Geometoryのシェーダーはライティング係数をアルファにも掛けるため、
    // アルファブレンドを有効にすると不透明な色でも半透明になります。
    SetBlendMode(BLEND_NONE);
    SetSamplerState(SAMPLER_LINEAR);

    m_camera.Update();

    const DirectX::XMFLOAT4X4 view = m_camera.GetView();
    const DirectX::XMFLOAT4X4 projection = m_camera.GetProj();

    RenderView::SetMatrices(view, projection);
    Geometory::SetView(view);
    Geometory::SetProjection(projection);
    Geometory::SetLightDirection(m_sceneLighting.m_direction);
    Geometory::EnableLight(true);
    ModelShader::SetSceneLighting(m_sceneLighting);
    ModelShader::SetCameraPosition(m_camera.GetPos());

    m_sceneRenderTarget->Clear(m_clearColor);
    m_depthStencil->Clear();

    return true;
}

/**
 * @brief オフスクリーンへ描画したシーンをバックバッファへ合成します。
 */
void RenderSystem::ResolveSceneToBackBuffer()
{
    if (!m_isInitialized || !m_renderTarget || !m_sceneRenderTarget
        || !m_screenQuad)
    {
        return;
    }

    RenderTarget* renderTargetPointer = m_renderTarget.get();
    SetRenderTargets(1, &renderTargetPointer, nullptr);
    PixelShader* pixelShader = m_postProcess.GetPixelShader();
    // 合成用シェーダーが無いままだと前フレームの内容が残り続けるため、
    // 描けなかった場合はバックバッファをクリアします。
    bool isDrawn = false;
    if (pixelShader != nullptr)
    {
        isDrawn = m_screenQuad->Draw(m_sceneRenderTarget->GetResource(), *pixelShader);
    }
    if (!isDrawn)
    {
        m_renderTarget->Clear(m_clearColor);
    }
    SetRenderTargets(1, &renderTargetPointer, m_depthStencil.get());
    SetCullingMode(D3D11_CULL_NONE);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
    SetBlendMode(BLEND_NONE);
    SetSamplerState(SAMPLER_LINEAR);
}

/**
 * @brief ポストプロセス設定を取得します。
 * @return ポストプロセス設定への参照を返します。
 */
PostProcess& RenderSystem::GetPostProcess()
{
    return m_postProcess;
}

// GameWorldを描画する関数
void RenderSystem::DrawWorld(const GameWorld& _world, const DrawOverride& _override)
{
    if (!m_isInitialized)
    {
        return;
    }

    ID3D11ShaderResourceView* shadowResource = nullptr;
    if (m_shadowMap)
    {
        shadowResource = m_shadowMap->GetResource();
    }
    ModelShader::SetShadowMap(shadowResource);
    Geometory::SetShadowMap(shadowResource);
    SetSamplerState(SAMPLER_LINEAR, 0);
    SetSamplerState(SAMPLER_SHADOW, 1);

    const auto planes = BuildClipPlanes(RenderView::GetView(), RenderView::GetProjection());
    _world.ForEachObject(
        [&_override, &planes](const GameObject& _object)
        {
            if (_object.IsDestroyRequested())
            {
                return;
            }

            const RendererComponent* renderer = _object.GetComponent<RendererComponent>();

            if (renderer == nullptr || !renderer->IsEnabled() || IsOutsideClipPlanes(*renderer, planes))
            {
                return;
            }

            if (!_override || !_override(_object, *renderer)) renderer->Draw();
        });
}

// 深度が確定したシーンに対し、見えている敵のシルエットだけを画面空間で広げます。
void RenderSystem::DrawModelOutlines(std::span<const ModelRendererComponent* const> _models)
{
    if (_models.empty() || !m_isInitialized) return;
    if (!m_outlineShader)
    {
        m_outlineShader = std::static_pointer_cast<PixelShader>(
            ShaderLibrary::Load("PS/PS_ModelOutline", SHADER_STAGE::PIXEL));
        if (!m_outlineShader) return;
    }
    if (!m_outlineMask || m_outlineMask->GetWidth() != m_sceneRenderTarget->GetWidth() ||
        m_outlineMask->GetHeight() != m_sceneRenderTarget->GetHeight())
    {
        auto mask = std::make_unique<RenderTarget>();
        if (FAILED(mask->Create(DXGI_FORMAT_R32_FLOAT, m_clientWidth, m_clientHeight))) return;
        m_outlineMask = std::move(mask);
    }

    constexpr float EMPTY_MASK[4]{};
    m_outlineMask->Clear(EMPTY_MASK);
    auto* target = m_outlineMask.get();
    SetRenderTargets(1, &target, m_depthStencil.get());
    SetDepthTest(DEPTH_ENABLE_TEST);
    ModelShader::SurfaceStyle maskStyle;
    maskStyle.depthMask = 1.0f;
    for (const auto* model : _models) model->DrawWithStyle(maskStyle);

    target = m_sceneRenderTarget.get();
    SetRenderTargets(1, &target, m_depthStencil.get());
    m_screenQuad->Draw(m_outlineMask->GetResource(), *m_outlineShader, DEPTH_ENABLE_TEST);
    m_outlineShader->SetShaderResource(0, nullptr);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
}

// GameWorldをライト視点の深度パスへ描画する関数
void RenderSystem::RenderShadowDepth(const GameWorld& _world)
{
    if (!m_isInitialized || !m_shadowMap || m_shadowMap->GetDepthView() == nullptr)
    {
        return;
    }

    if (m_shadowMap->GetResolution() != m_shadowSettings.m_resolution)
    {
        if (!m_shadowMap->Create(m_shadowSettings.m_resolution))
        {
            Logger::Error("[RenderSystem] Failed to recreate the shadow map; keeping the previous resolution.");
            // 失敗した要求を元へ戻し、毎フレームの再生成とエラーログを防ぎます。
            // ShadowMapが保持した既存リソースで、このフレームも影を描画します。
            m_shadowSettings.m_resolution = m_shadowMap->GetResolution();
        }
    }

    const ShadowMath::Matrices matrices = BuildShadowMatrices();
    ShadowConstants shadowConstants;
    shadowConstants.m_view = matrices.m_view;
    shadowConstants.m_projection = matrices.m_projection;
    shadowConstants.m_parameters = DirectX::XMFLOAT4(
        m_shadowSettings.m_constantBias,
        m_shadowSettings.m_normalOffset,
        static_cast<float>(m_shadowMap->GetResolution()),
        static_cast<float>(m_sceneLighting.m_isShadowEnabled));
    shadowConstants.m_ambient = DirectX::XMFLOAT4(
        m_sceneLighting.m_ambientColor.x,
        m_sceneLighting.m_ambientColor.y,
        m_sceneLighting.m_ambientColor.z,
        m_sceneLighting.m_ambientIntensity);
    ModelShader::SetShadowData(shadowConstants);
    Geometory::SetShadowData(shadowConstants);

    ModelShader::SetShadowMap(nullptr);
    Geometory::SetShadowMap(nullptr);
    // シャドウ深度を書き込む前に、同じリソースをピクセルシェーダーから外します。
    ID3D11ShaderResourceView* nullShadowResource = nullptr;
    GetContext()->PSSetShaderResources(2, 1, &nullShadowResource);
    ID3D11RenderTargetView* noRenderTarget = nullptr;
    GetContext()->OMSetRenderTargets(0, &noRenderTarget, m_shadowMap->GetDepthView());
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(m_shadowMap->GetResolution());
    viewport.Height = static_cast<float>(m_shadowMap->GetResolution());
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    GetContext()->RSSetViewports(1, &viewport);
    m_shadowMap->Clear();
    SetShadowRasterizerState(
        m_shadowSettings.m_depthBias,
        m_shadowSettings.m_slopeScaledDepthBias);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
    SetBlendMode(BLEND_NONE);

    RenderView::SetMatrices(matrices.m_view, matrices.m_projection);
    Geometory::SetView(matrices.m_view);
    Geometory::SetProjection(matrices.m_projection);
    const auto planes = BuildClipPlanes(matrices.m_view, matrices.m_projection);
    _world.ForEachObject(
        [&planes](const GameObject& _object)
        {
            if (_object.IsDestroyRequested())
            {
                return;
            }
            const RendererComponent* renderer = _object.GetComponent<RendererComponent>();
            if (renderer == nullptr || !renderer->IsEnabled() || IsOutsideClipPlanes(*renderer, planes))
            {
                return;
            }
            renderer->DrawShadowDepth();
        });

    // 深度パスでは色を書かないため、残っているピクセルシェーダーを外します。
    PixelShader::Unbind();

    RenderTarget* renderTargetPointer = m_sceneRenderTarget.get();
    SetRenderTargets(1, &renderTargetPointer, m_depthStencil.get());
    SetCullingMode(D3D11_CULL_NONE);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
    SetBlendMode(BLEND_NONE);
    SetSamplerState(SAMPLER_LINEAR);
    const DirectX::XMFLOAT4X4 view = m_camera.GetView();
    const DirectX::XMFLOAT4X4 projection = m_camera.GetProj();
    RenderView::SetMatrices(view, projection);
    Geometory::SetView(view);
    Geometory::SetProjection(projection);
}

// カメラ前方の注視点を中心に、平行光源の影用ビュー・射影行列を求める関数
ShadowMath::Matrices RenderSystem::BuildShadowMatrices()
{
    const DirectX::XMFLOAT3 cameraPosition = m_camera.GetPos();
    const DirectX::XMFLOAT3 cameraLook = m_camera.GetLook();
    DirectX::XMVECTOR forward = DirectX::XMVectorSubtract(
        DirectX::XMLoadFloat3(&cameraLook),
        DirectX::XMLoadFloat3(&cameraPosition));
    if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(forward)) <= 0.000001f)
    {
        forward = DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
    }
    forward = DirectX::XMVector3Normalize(forward);
    DirectX::XMFLOAT3 focusPoint;
    DirectX::XMStoreFloat3(
        &focusPoint,
        DirectX::XMVectorAdd(
            DirectX::XMLoadFloat3(&cameraPosition),
            DirectX::XMVectorScale(forward, 20.0f)));

    return ShadowMath::BuildMatrices(
        focusPoint,
        m_sceneLighting.m_direction,
        m_shadowSettings.m_extent,
        m_shadowMap->GetResolution());
}

// 現在のシャドウマップSRVを取得する関数
ID3D11ShaderResourceView* RenderSystem::GetShadowMapResource() const
{
    if (m_shadowMap)
    {
        return m_shadowMap->GetResource();
    }
    return nullptr;
}

// 現在のシャドウマップ解像度を取得する関数
UINT RenderSystem::GetShadowMapResolution() const
{
    if (m_shadowMap)
    {
        return m_shadowMap->GetResolution();
    }
    return 0;
}

// シャドウマップのデバッグ設定を取得する関数
ShadowSettings& RenderSystem::GetShadowSettings()
{
    return m_shadowSettings;
}

#ifdef _DEBUG
// GameWorld内の有効な3D Colliderをワイヤーフレームで描画する関数
void RenderSystem::DrawColliderDebug(const GameWorld& _world)
{
    if (!m_isInitialized)
    {
        return;
    }

    _world.ForEachObject(
        [](const GameObject& _object)
        {
            if (_object.IsDestroyRequested())
            {
                return;
            }

            const Collider3DComponent* collider = _object.GetComponent<Collider3DComponent>();
            if (collider == nullptr || !collider->IsEnabled() || collider->GetOwner() == nullptr)
            {
                return;
            }

            DirectX::XMFLOAT4 color;
            if (collider->IsTrigger())
            {
                color = DirectX::XMFLOAT4{ 1.0f, 0.2f, 1.0f, 1.0f };
            }
            else
            {
                color = GetColliderDebugColor(collider->GetCollisionLayer());
            }

            if (const auto* cube = dynamic_cast<const CubeCollider3DComponent*>(collider))
            {
                // 描画用Transformの上書きがあるColliderは、表示用の補間済みTransformへ揃えます。
                if (_object.HasRenderTransformOverride())
                {
                    AddCubeColliderDebug(*cube, _object.GetRenderTransform(), color);
                }
                else
                {
                    AddCubeColliderDebug(*cube, _object.GetTransform(), color);
                }
            }
            else if (const auto* sphere = dynamic_cast<const SphereCollider3DComponent*>(collider))
            {
                AddSphereColliderDebug(*sphere, color);
            }
            else if (const auto* cylinder = dynamic_cast<const CylinderCollider3DComponent*>(collider))
            {
                AddCylinderColliderDebug(*cylinder, color);
            }
            else if (const auto* capsule = dynamic_cast<const CapsuleCollider3DComponent*>(collider))
            {
                AddCapsuleColliderDebug(*capsule, color);
            }
            else if (const auto* plane = dynamic_cast<const PlaneCollider3DComponent*>(collider))
            {
                AddPlaneColliderDebug(*plane, color);
            }
        });

    Geometory::DrawLines();
}

// ライト錐台をワイヤーフレームで描画する関数
void RenderSystem::DrawShadowFrustum()
{
    if (!m_isInitialized || !m_shadowSettings.m_isFrustumVisible || !m_shadowMap)
    {
        return;
    }

    const ShadowMath::Matrices matrices = BuildShadowMatrices();
    const DirectX::XMMATRIX view = DirectX::XMMatrixTranspose(
        DirectX::XMLoadFloat4x4(&matrices.m_view));
    const DirectX::XMMATRIX projection = DirectX::XMMatrixTranspose(
        DirectX::XMLoadFloat4x4(&matrices.m_projection));
    const DirectX::XMMATRIX inverseViewProjection = DirectX::XMMatrixInverse(
        nullptr,
        view * projection);

    std::array<DirectX::XMFLOAT3, 8> corners{};
    const float clipCoordinates[2] = { -1.0f, 1.0f };
    const float depthCoordinates[2] = { 0.0f, 1.0f };
    for (int depthIndex = 0; depthIndex < 2; ++depthIndex)
    {
        for (int yIndex = 0; yIndex < 2; ++yIndex)
        {
            for (int xIndex = 0; xIndex < 2; ++xIndex)
            {
                const int index = depthIndex * 4 + yIndex * 2 + xIndex;
                const DirectX::XMVECTOR corner = DirectX::XMVector3TransformCoord(
                    DirectX::XMVectorSet(
                        clipCoordinates[xIndex],
                        clipCoordinates[yIndex],
                        depthCoordinates[depthIndex],
                        1.0f),
                    inverseViewProjection);
                DirectX::XMStoreFloat3(&corners[index], corner);
            }
        }
    }

    static constexpr int edges[][2] = {
        { 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 },
        { 4, 5 }, { 5, 7 }, { 7, 6 }, { 6, 4 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    };
    const DirectX::XMFLOAT4 color{ 1.0f, 0.8f, 0.1f, 1.0f };
    for (const auto& edge : edges)
    {
        Geometory::AddLine(corners[edge[0]], color, corners[edge[1]], color);
    }
    Geometory::DrawLines();
}
#endif

// グリッド状の補助線を描画する関数
void RenderSystem::DrawGrid(int _halfLineCount, float _interval)
{
    if (!m_isInitialized || _halfLineCount <= 0 || _interval <= 0.0f)
    {
        return;
    }

    const float length = static_cast<float>(_halfLineCount) * _interval;
    const DirectX::XMFLOAT4 lineColor(0.4f, 0.4f, 0.4f, 1.0f);

    for (int index = -_halfLineCount; index <= _halfLineCount; ++index)
    {
        const float offset = static_cast<float>(index) * _interval;

        Geometory::AddLine(
            DirectX::XMFLOAT3(offset, 0.0f, -length), lineColor,
            DirectX::XMFLOAT3(offset, 0.0f, length), lineColor);
        Geometory::AddLine(
            DirectX::XMFLOAT3(-length, 0.0f, offset), lineColor,
            DirectX::XMFLOAT3(length, 0.0f, offset), lineColor);
    }

    Geometory::DrawLines();
}

// フレームの描画を終了する関数
void RenderSystem::DrawInterestRange(const Vector3& _center, float _radius, float _hysteresis)
{
    if (!m_isInitialized)
    {
        return;
    }
    if (_radius <= 0.0f)
    {
        return;
    }
    constexpr int CIRCLE_SEGMENTS = 128;
    constexpr float TWO_PI = 6.28318530718f;
    const auto drawCircle = [&](float _circleRadius, const DirectX::XMFLOAT4& _color)
    {
        for (int segment = 0; segment < CIRCLE_SEGMENTS; ++segment)
        {
            const float startAngle = TWO_PI * static_cast<float>(segment) / CIRCLE_SEGMENTS;
            const float endAngle = TWO_PI * static_cast<float>(segment + 1) / CIRCLE_SEGMENTS;
            Geometory::AddLine(
                {_center.x + std::cos(startAngle) * _circleRadius, _center.y,
                    _center.z + std::sin(startAngle) * _circleRadius}, _color,
                {_center.x + std::cos(endAngle) * _circleRadius, _center.y,
                    _center.z + std::sin(endAngle) * _circleRadius}, _color);
        }
    };
    drawCircle(_radius, {0.15f, 1.0f, 0.3f, 1.0f});
    if (_hysteresis > 0.0f)
    {
        drawCircle(_radius + _hysteresis, {1.0f, 0.7f, 0.1f, 1.0f});
    }
    Geometory::DrawLines();
}

void RenderSystem::EndFrame()
{
    if (!m_isInitialized)
    {
        return;
    }

    SwapDirectX();
}

// シーン全体のライティング設定を置き換える関数
void RenderSystem::SetSceneLighting(const SceneLighting& _lighting)
{
    m_sceneLighting = _lighting;
}

// シーン全体のライティング設定を取得する関数
SceneLighting& RenderSystem::GetSceneLighting()
{
    return m_sceneLighting;
}

// シーン全体のライティング設定を読み取り専用で取得する関数
const SceneLighting& RenderSystem::GetSceneLighting() const
{
    return m_sceneLighting;
}

// カメラを取得する関数
SceneCamera& RenderSystem::GetCamera()
{
    return m_camera;
}

// カメラを読み取り専用で取得する関数
const SceneCamera& RenderSystem::GetCamera() const
{
    return m_camera;
}

// 初期化済みかを確認する関数
bool RenderSystem::IsInitialized() const
{
    return m_isInitialized;
}
