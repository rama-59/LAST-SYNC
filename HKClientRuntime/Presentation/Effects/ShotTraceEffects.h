#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <vector>
#include "03-Math/Vector.h"
#include "HKGameShared/Network/ProjectileSerializer.h"
#include "13-Render/Core/MeshBuffer.h"
#include "13-Render/Core/Shader.h"

class SceneCamera;

// サーバー確定の射線を短時間描くだけ。World・衝突・予測には参加しない。
class ShotTraceEffects
{
public:
    using Clock = std::chrono::steady_clock;
    using MuzzleResolver = std::function<bool(std::uint32_t, Vector3&)>;
    static constexpr float LIFETIME_SECONDS = 0.08f;
    static constexpr std::size_t MAX_TRACES = 256;
    struct Vertex
    {
        Vector3 m_position;
        DirectX::XMFLOAT4 m_color;
        Vector3 m_normal{0.0f, 1.0f, 0.0f};
    };

    void Add(const ShotTraceMessage& _message, Clock::time_point _now = Clock::now());
    void Clear();
    void Shutdown();
    void Draw(SceneCamera& _camera, Clock::time_point _now = Clock::now(),
        const MuzzleResolver& _resolveMuzzle = {});

    // 描画と試験で同じ頂点生成を使う。時刻は描画 dt ではなく実経過時間。
    std::vector<Vertex> BuildVertices(const Vector3& _cameraPosition,
        const Vector3& _cameraForward, Clock::time_point _now = Clock::now(),
        const MuzzleResolver& _resolveMuzzle = {});

private:
    struct Trace
    {
        ShotTraceMessage m_message;
        Clock::time_point m_created;
    };
    std::vector<Trace> m_traces;
    std::unique_ptr<MeshBuffer> m_mesh;
    std::shared_ptr<VertexShader> m_vertexShader;
    std::shared_ptr<PixelShader> m_pixelShader;
};
