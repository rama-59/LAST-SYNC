#include "ShotTraceEffects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include "10-Resource/ShaderLibrary.h"
#include "13-Render/Camera/SceneCamera.h"
#include "13-Render/Core/ShadowConstants.h"

namespace
{
    using Vertex = ShotTraceEffects::Vertex;
    constexpr std::size_t VERTICES_PER_RIBBON = 24;
    constexpr std::size_t MAX_VERTICES = ShotTraceEffects::MAX_TRACES * VERTICES_PER_RIBBON * 4;

    Vector3 Perpendicular(const Vector3& _direction)
    {
        Vector3 reference{0.0f, 1.0f, 0.0f};
        if (std::abs(_direction.y) > 0.9f)
        {
            reference = {1.0f, 0.0f, 0.0f};
        }
        Vector3 side = _direction.Cross(reference);
        side.Normalize();
        return side;
    }

    void AppendRibbon(std::vector<Vertex>& _vertices, const Vector3& _start,
        const Vector3& _end, const Vector3& _side, float _halfWidth, float _alpha)
    {
        // 白い中心から薄黄色、透明な縁へ。加算でも四角い輪郭を残さない。
        const std::array<float, 5> offsets{-1.0f, -0.3f, 0.0f, 0.3f, 1.0f};
        const std::array<DirectX::XMFLOAT4, 5> colors{{
            {1.0f, 0.9f, 0.45f, 0.0f}, {1.0f, 0.95f, 0.65f, _alpha * 0.65f},
            {1.0f, 1.0f, 1.0f, _alpha}, {1.0f, 0.95f, 0.65f, _alpha * 0.65f},
            {1.0f, 0.9f, 0.45f, 0.0f}}};
        for (std::size_t index = 0; index < 4; ++index)
        {
            const Vector3 first = _side * (_halfWidth * offsets[index]);
            const Vector3 second = _side * (_halfWidth * offsets[index + 1]);
            const Vertex a{_start + first, colors[index]};
            const Vertex b{_end + first, colors[index]};
            const Vertex c{_end + second, colors[index + 1]};
            const Vertex d{_start + second, colors[index + 1]};
            _vertices.insert(_vertices.end(), {a, b, c, a, c, d});
        }
    }
}

void ShotTraceEffects::Add(const ShotTraceMessage& _message, Clock::time_point _now)
{
    // 呼び出し元で検証済みの通知だけを保持。大量受信でも演出のメモリを制限する。
    if (m_traces.size() >= MAX_TRACES)
    {
        m_traces.erase(m_traces.begin());
    }
    m_traces.push_back({_message, _now});
}

void ShotTraceEffects::Clear()
{
    m_traces.clear();
}

void ShotTraceEffects::Shutdown()
{
    Clear();
    m_mesh.reset();
    m_vertexShader.reset();
    m_pixelShader.reset();
}

std::vector<ShotTraceEffects::Vertex> ShotTraceEffects::BuildVertices(
    const Vector3& _cameraPosition, const Vector3& _cameraForward, Clock::time_point _now,
    const MuzzleResolver& _resolveMuzzle)
{
    std::erase_if(m_traces, [_now](const Trace& _trace)
    {
        return std::chrono::duration<float>(_now - _trace.m_created).count() >= LIFETIME_SECONDS;
    });
    std::vector<Vertex> vertices;
    vertices.reserve(m_traces.size() * VERTICES_PER_RIBBON * 4);
    Vector3 forward = _cameraForward;
    if (forward.LengthSquared() < 0.000001f)
    {
        forward = {0.0f, 0.0f, 1.0f};
    }
    forward.Normalize();
    const Vector3 cameraRight = Perpendicular(forward);
    const Vector3 cameraUp = cameraRight.Cross(forward);

    for (const Trace& trace : m_traces)
    {
        const float age = std::chrono::duration<float>(_now - trace.m_created).count();
        const float progress = (std::clamp)(age / LIFETIME_SECONDS, 0.0f, 1.0f);
        const float alpha = (1.0f - progress) * (1.0f - progress);
        const ShotTraceMessage& message = trace.m_message;
        // 発射点を取得できない場合はサーバーの座標を使い、確定した終点と判定は変更しない。
        Vector3 origin = message.m_origin;
        if (_resolveMuzzle)
        {
            Vector3 muzzle;
            if (_resolveMuzzle(message.m_shooterClientId, muzzle))
            {
                origin = muzzle;
            }
        }
        const Vector3 segment = message.m_endpoint - origin;
        if (segment.LengthSquared() > 0.00000001f)
        {
            Vector3 direction = segment;
            direction.Normalize();
            Vector3 toCamera = _cameraPosition - (origin + message.m_endpoint) * 0.5f;
            Vector3 side = direction.Cross(toCamera);
            const bool isEndOn = side.LengthSquared() < 0.000001f * (std::max)(toCamera.LengthSquared(), 1.0f);
            // 射線の真後ろ・真前でもゼロベクトルを正規化しない。
            if (isEndOn)
            {
                side = Perpendicular(direction);
            }
            side.Normalize();
            AppendRibbon(vertices, origin, message.m_endpoint, side, 0.018f, alpha);
            if (isEndOn)
            {
                // 軸上では板が線に潰れるため、発射点にだけ小さい光の断面を添える。
                AppendRibbon(vertices, origin - cameraRight * 0.018f,
                    origin + cameraRight * 0.018f, cameraUp, 0.018f, alpha);
            }
        }

        // 最大射程の端に偽の着弾を出さない。ゼロ距離命中でも火花は表示する。
        if (message.m_kind == SHOT_HIT_KIND::MISS)
        {
            continue;
        }
        const float radius = 0.045f + progress * 0.035f;
        AppendRibbon(vertices, message.m_endpoint - cameraRight * radius,
            message.m_endpoint + cameraRight * radius, cameraUp, 0.012f, alpha);
        AppendRibbon(vertices, message.m_endpoint - cameraUp * radius,
            message.m_endpoint + cameraUp * radius, cameraRight, 0.012f, alpha);
    }
    return vertices;
}

void ShotTraceEffects::Draw(SceneCamera& _camera, Clock::time_point _now, const MuzzleResolver& _resolveMuzzle)
{
    const Vector3 cameraPosition = _camera.GetPos();
    auto vertices = BuildVertices(cameraPosition, Vector3(_camera.GetLook()) - cameraPosition, _now, _resolveMuzzle);
    if (vertices.empty())
    {
        return;
    }
    const auto vertexCount = static_cast<int>(vertices.size());
    // MeshBuffer::Write は固定容量分を読む。未使用部分も確保して範囲外読取りを防ぐ。
    vertices.resize(MAX_VERTICES);
    if (!m_mesh)
    {
        m_vertexShader = std::static_pointer_cast<VertexShader>(ShaderLibrary::Load("VS/VS_Geometory", SHADER_STAGE::VERTEX));
        m_pixelShader = std::static_pointer_cast<PixelShader>(ShaderLibrary::Load("PS/PS_Geometory", SHADER_STAGE::PIXEL));
        MeshBuffer::Description description{};
        description.m_pVtx = vertices.data();
        description.m_vtxSize = sizeof(Vertex);
        description.m_vtxCount = static_cast<UINT>(MAX_VERTICES);
        description.m_isWrite = true;
        description.m_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        m_mesh = std::make_unique<MeshBuffer>(description);
    }
    if (!m_vertexShader)
    {
        return;
    }
    if (!m_pixelShader)
    {
        return;
    }
    if (!m_mesh->IsValid())
    {
        return;
    }
    if (FAILED(m_mesh->Write(vertices.data())))
    {
        return;
    }

    DirectX::XMFLOAT4X4 matrices[3];
    DirectX::XMStoreFloat4x4(&matrices[0], DirectX::XMMatrixIdentity());
    matrices[1] = _camera.GetView();
    matrices[2] = _camera.GetProj();
    DirectX::XMFLOAT4 parameters[2]{{1, 1, 1, 1}, {0, 1, 0, 1}};
    ShadowConstants shadow{};
    shadow.m_ambient = {0, 0, 0, 0};
    m_vertexShader->WriteBuffer(0, matrices);
    m_vertexShader->WriteBuffer(1, parameters);
    m_vertexShader->Bind();
    m_pixelShader->WriteBuffer(4, &shadow);
    m_pixelShader->SetShaderResource(2, nullptr);
    m_pixelShader->Bind();

    // 不透明ワールドの後に描く。壁の深度を読むが、光で深度を塗りつぶさない。
    SetCullingMode(D3D11_CULL_NONE);
    SetDepthTest(DEPTH_ENABLE_TEST);
    SetBlendMode(BLEND_ADDALPHA);
    m_mesh->Draw(vertexCount);
    SetBlendMode(BLEND_NONE);
    SetDepthTest(DEPTH_ENABLE_WRITE_TEST);
}
