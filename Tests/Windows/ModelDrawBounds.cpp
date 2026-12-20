#include <Windows.h>
#include "HKengine/13-Render/Core/ModelDrawBounds.h"
#include "HKengine/99-ThirdParty/Include/directxtk/include/SimpleMath.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace DirectX;

namespace
{
    /** @brief 検証失敗時に理由を表示して終了します。 */
    void Require(bool _condition, const char* _message)
    {
        if (!_condition) { std::fprintf(stderr, "%s\n", _message); std::exit(1); }
    }

    /** @brief 行列を保存形式へ変換します。 */
    XMFLOAT4X4 Store(FXMMATRIX _matrix)
    {
        XMFLOAT4X4 result;
        XMStoreFloat4x4(&result, _matrix);
        return result;
    }

    /** @brief シェーダーと同じ位置・重みを保持します。 */
    struct Vertex
    {
        XMFLOAT3 position;
        int indices[4];
        float weights[4];
    };

    /** @brief GPUと同じ積和・フォールバック・同次除算の結果が境界内か検証します。 */
    void CheckVertices(const std::vector<Vertex>& _vertices, std::span<const XMFLOAT4X4> _palette,
        FXMMATRIX _world, const BoundingBox& _bounds)
    {
        for (const Vertex& vertex : _vertices)
        {
            XMVECTOR point = XMVectorSet(vertex.position.x, vertex.position.y, vertex.position.z, 1.0f);
            XMVECTOR posed = XMVectorZero();
            float totalWeight = 0.0f;
            for (int influence = 0; influence < 4; ++influence)
            {
                const int bone = vertex.indices[influence];
                if (bone < 0 || bone >= 256) continue;
                const XMMATRIX pose = bone < static_cast<int>(_palette.size())
                    ? XMLoadFloat4x4(&_palette[bone]) : XMMatrixIdentity();
                posed = XMVectorAdd(posed, XMVectorScale(XMVector4Transform(point, pose), vertex.weights[influence]));
                totalWeight += vertex.weights[influence];
            }
            if (totalWeight < 1e-4f) posed = point;
            XMVECTOR world = XMVector4Transform(posed, _world);
            world = XMVectorDivide(world, XMVectorSplatW(world));
            Require(_bounds.Contains(world) != DISJOINT, "skinned vertex escaped current pose bounds");
        }
    }
}

/** @brief 静的・スキン・異常入力と数値誤差をCPUで検証します。 */
int main()
{
    ModelDrawBounds::Cache cache;
    BoundingBox bounds;
    std::vector<XMFLOAT4X4> palette{ Store(XMMatrixIdentity()), Store(XMMatrixIdentity()) };
    const auto paletteSpan = std::span<const XMFLOAT4X4>(palette);
    Require(!cache.TryGetWorldBounds(XMMatrixIdentity(), paletteSpan, bounds), "empty cache must fail open");
    std::vector<Vertex> vertices;
    std::mt19937 random(7319);
    std::uniform_real_distribution<float> position(-100.0f, 100.0f);
    std::uniform_real_distribution<float> weight(0.0f, 1.0f);
    for (int index = 0; index < 1000; ++index)
    {
        Vertex vertex{ { position(random), position(random), position(random) }, { 0, 1, -1, -1 }, {} };
        vertex.weights[0] = weight(random);
        vertex.weights[1] = weight(random);
        const float sum = vertex.weights[0] + vertex.weights[1];
        vertex.weights[0] /= sum;
        vertex.weights[1] /= sum;
        if (index % 7 == 0) { vertex.weights[0] *= 0.5f; vertex.weights[1] *= 0.5f; }
        if (index % 11 == 0) vertex.indices[1] = 255;
        if (index % 5 == 0) vertex.weights[0] = vertex.weights[1] = 0.0f;
        vertices.push_back(vertex);
        cache.IncludeVertex(vertex.position, vertex.indices, vertex.weights);
    }
    for (int frame = 0; frame < 100; ++frame)
    {
        const float phase = frame * 0.07f;
        palette[0] = Store(XMMatrixScaling(1.5f, 0.3f, 2.0f) * XMMatrixRotationZ(phase)
            * XMMatrixTranslation(10.0f, -5.0f, 17.0f));
        palette[1] = Store(XMMatrixRotationY(-phase) * XMMatrixTranslation(-35.0f, 20.0f, 30.0f));
        palette[1]._44 = 0.99999988f;
        const XMMATRIX world = XMMatrixScaling(-0.01f, 0.02f, 0.015f) * XMMatrixRotationY(phase)
            * XMMatrixTranslation(frame % 2 == 0 ? 1e7f : 0.0f, 7.0f, 8.0f);
        Require(cache.TryGetWorldBounds(world, paletteSpan, bounds), "finite skinned pose must produce bounds");
        CheckVertices(vertices, paletteSpan, world, bounds);
        XMFLOAT3 probe;
        Require(cache.TryGetWorldProbe(world, paletteSpan, probe), "unweighted probe missing");
        Require(bounds.Contains(XMLoadFloat3(&probe)) != DISJOINT, "unweighted probe escaped bounds");
    }
    Require(cache.TryGetWorldBounds(XMMatrixIdentity(), std::span<const XMFLOAT4X4>{}, bounds), "static bounds missing");
    const DirectX::SimpleMath::Matrix enginePalette[]{ XMMatrixIdentity(), XMMatrixIdentity() };
    Require(cache.TryGetWorldBounds(XMMatrixIdentity(), std::span<const DirectX::SimpleMath::Matrix>(enginePalette), bounds),
        "engine Matrix palette must produce bounds");
    ModelDrawBounds::Cache weightedCache;
    const int weightedIndices[]{ 1, -1, -1, -1 };
    const float weightedWeights[]{ 1.0f, 0.0f, 0.0f, 0.0f };
    weightedCache.IncludeVertex({ 2.0f, 3.0f, -1.0f }, weightedIndices, weightedWeights);
    weightedCache.IncludeVertex({ 4.0f, 7.0f, 5.0f }, weightedIndices, weightedWeights);
    XMFLOAT3 probe;
    const XMMATRIX offsetWorld = XMMatrixScaling(0.01f, 0.02f, 0.03f)
        * XMMatrixRotationZ(0.7f) * XMMatrixTranslation(50.0f, 12.0f, -100.0f);
    Require(weightedCache.TryGetWorldBounds(offsetWorld, paletteSpan, bounds), "weighted bounds missing");
    Require(weightedCache.TryGetWorldProbe(offsetWorld, paletteSpan, probe), "weighted probe missing");
    Require(bounds.Contains(XMLoadFloat3(&probe)) != DISJOINT, "weighted probe escaped offset bounds");
    Require(weightedCache.TryGetWorldProbe(offsetWorld, std::span<const DirectX::SimpleMath::Matrix>(enginePalette), probe),
        "engine Matrix probe missing");
    Require(weightedCache.TryGetWorldBounds(offsetWorld, std::span<const XMFLOAT4X4>{}, bounds), "static offset bounds missing");
    Require(weightedCache.TryGetWorldProbe(offsetWorld, std::span<const XMFLOAT4X4>{}, probe), "static probe missing");
    Require(bounds.Contains(XMLoadFloat3(&probe)) != DISJOINT, "static probe escaped offset bounds");
    Require(cache.TryGetWorldBounds(XMMatrixIdentity(), std::span<const XMFLOAT4X4>{}, bounds), "static bounds missing");
    for (const Vertex& vertex : vertices)
        Require(bounds.Contains(XMLoadFloat3(&vertex.position)) != DISJOINT, "static vertex escaped bounds");
    palette[0]._11 = std::numeric_limits<float>::quiet_NaN();
    Require(!cache.TryGetWorldBounds(XMMatrixIdentity(), paletteSpan, bounds), "nonfinite pose must fail open");
    palette[0] = Store(XMMatrixIdentity());
    palette[0]._14 = 0.01f;
    Require(!cache.TryGetWorldBounds(XMMatrixIdentity(), paletteSpan, bounds), "projective pose must fail open");
    palette[0] = Store(XMMatrixIdentity());
    Vertex negative{ {}, { 0, 1, -1, -1 }, { -0.5f, 1.5f, 0.0f, 0.0f } };
    cache.IncludeVertex(negative.position, negative.indices, negative.weights);
    Require(!cache.TryGetWorldBounds(XMMatrixIdentity(), paletteSpan, bounds), "negative weights must fail open");
    std::puts("ModelDrawBounds: 100000 shader-equivalent skinned vertices and fail-open checks passed");
    return 0;
}
