#include "HKClientRuntime/Presentation/UI/Hud/NametagVisibility.h"

#include "HKClientRuntime/Presentation/Visibility/WallOcclusion.h"
#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{
    int checks = 0;
    /** @brief Releaseでも有効な検証を行います。 @param[in] _condition 成功条件です。 @param[in] _label 検証名です。 */
    void Check(bool _condition, const char* _label)
    {
        ++checks;
        if (!_condition)
        {
            std::cerr << "FAIL: " << _label << '\n';
            std::exit(1);
        }
    }
    /** @brief 試験用OBBを作ります。 @param[in] _center 中心です。 @param[in] _extents 半径です。
     * @param[in] _yaw Y回転です。 @return OBBです。 */
    DirectX::BoundingOrientedBox Box(DirectX::XMFLOAT3 _center, DirectX::XMFLOAT3 _extents, float _yaw = 0.0f)
    {
        DirectX::XMFLOAT4 rotation;
        DirectX::XMStoreFloat4(&rotation, DirectX::XMQuaternionRotationRollPitchYaw(0.0f, _yaw, 0.0f));
        return { _center, _extents, rotation };
    }
}

/** @brief 壁際・隙間・複数の壁・クリップ面と、マップ切替時の境界を検証します。 */
static void TestWallOcclusion()
{
    const WallOcclusion::View view{ {0,0,0}, {0,0,1}, .2f, 1000.f };
    WallOcclusion walls;
    const DirectX::BoundingBox enemy({0,0,10}, {.5f,1.f,.4f});
    walls.Build({Box({0,0,5}, {2,3,.1f})});
    Check(walls.Hides(view, enemy), "opaque wall hides whole player");
    Check(walls.HasWallBefore(view, enemy.Center), "anchor hits wall");
    Check(!walls.HasWallBefore(view, {20,0,10}), "clear anchor skips pose bounds");
    Check(!walls.Hides(view, {{0,0,5}, {2,3,.1f}}), "wall cannot hide itself");
    Check(!walls.Hides(view, {{0,0,3}, {.5f,1,.5f}}), "wall behind target");
    Check(!walls.Hides(view, {{0,0,10}, {4.2f,1,.4f}}), "tip of attachment exposed");
    Check(!walls.Hides({{6,0,0},{0,0,1},.2f,1000.f}, enemy), "camera motion shows enemy immediately");
    walls.Build({Box({0,0,5}, {3,2,.12f}, DirectX::XM_PIDIV4)});
    Check(walls.Hides(view, enemy), "rotated solid wall hides player");
    walls.Build({Box({0,0,.12f}, {2,2,.03f})});
    Check(!walls.Hides(view, enemy), "wall before near plane");
    walls.Build({Box({0,0,0}, {2,2,1})});
    Check(!walls.Hides(view, enemy), "camera inside wall");
    walls.Build({Box({0,0,5}, {2,2,.1f})});
    Check(!walls.Hides(view, {{0,0,999.9f},{1,1,.3f}}), "far clip crossing");
    Check(!walls.Hides(view, {{0,0,3},{1,1,3}}), "near clip crossing");
    Check(!walls.Hides(view, {{0,0,10},{-1,1,1}}), "malformed extent");
    Check(!walls.Hides(view, {{NAN,0,10},{1,1,1}}), "NaN bounds");
    const DirectX::BoundingBox wide({0,0,11}, {3,.5f,.1f});
    walls.Build({Box({-1,0,5},{1.1f,1,.1f}),Box({1,0,5},{1.1f,1,.1f})});
    Check(walls.Hides(view, wide), "overlapping walls jointly cover target");
    walls.Build({Box({-.95f,0,5},{.65f,1,.01f}),Box({1,0,5},{1.1f,1,.01f})});
    Check(!walls.Hides(view, wide), "off-center gap between walls remains visible");
    walls.Build({Box({0,0,5},{2,2,0})});
    Check(!walls.Hides(view, enemy), "degenerate wall fails open");
    walls.Clear();
    Check(!walls.Hides(view, enemy), "no stale wall from old map");
}

/** @brief 画面判定の順序、有限Ray、薄い回転壁、フレーム間遷移とマップ交換を検証します。 @return 成功時は0です。 */
int main()
{
    DirectX::XMFLOAT4X4 viewProjection;
    DirectX::XMStoreFloat4x4(&viewProjection, DirectX::XMMatrixPerspectiveFovLH(DirectX::XM_PIDIV2, 1.0f, 0.2f, 100.0f));
    DirectX::XMFLOAT2 screen;
    Check(ProjectNametagPoint({ 0, 0, 10 }, viewProjection, screen), "center on screen");
    Check(screen.x == 0.5f && screen.y == 0.5f, "center projection");
    int rayCount = 0;
    const auto clearRay = [&]() { ++rayCount; return false; };
    const DirectX::XMFLOAT3 offscreen[] = {
        { 20, 0, 10 }, { -20, 0, 10 }, { 0, 20, 10 }, { 0, -20, 10 },
        { 0, 0, -10 }, { 0, 0, 0 }, { 0, 0, 0.1f }, { 0, 0, 101 },
        { std::numeric_limits<float>::quiet_NaN(), 0, 10 }, { 0, 0, std::numeric_limits<float>::infinity() }
    };
    for (const auto point : offscreen)
    {
        Check(!IsNametagVisible(point, viewProjection, clearRay), "frustum exclusion");
    }
    Check(rayCount == 0, "offscreen does not issue ray");
    Check(ProjectNametagPoint({ 0, -4, 5 }, viewProjection, screen), "head on screen");
    Check(!IsNametagVisible({ 0, -6, 5 }, viewProjection, clearRay), "head only does not qualify torso");
    Check(rayCount == 0, "head only skips ray");

    const DirectX::XMFLOAT3 camera{ 0, 0, 0 }, torso{ 0, 0, 10 };
    NametagOcclusion cache;
    const auto visible = [&]()
    {
        return IsNametagVisible(torso, viewProjection, [&]() { ++rayCount; return cache.IsOccluded(camera, torso); });
    };
    Check(visible(), "clear center visible");
    Check(rayCount == 1, "on screen issues ray");
    cache.Build({ Box({ 0, 0, 5 }, { 2, 0.2f, 0.0001f }) });
    Check(!visible(), "thin wall immediately hides");
    Check(!cache.IsOccluded(camera, { 0, 2, 10 }), "head ray clear while torso blocked");
    Check(!visible(), "clear head never overrides blocked torso");
    cache.Build({ Box({ 3, 0, 5 }, { 1, 2, 0.1f }) });
    Check(visible(), "moving behind wall immediately shows");
    cache.Build({ Box({ 0, 0, 5 }, { 2, 2, 0.0001f }, DirectX::XM_PIDIV4) });
    Check(!visible(), "rotated thin wall occludes");
    Check(!cache.IsOccluded(camera, { 6, 0, 10 }), "ray beside rotated wall clear");
    cache.Build({ Box({ 0, 0, 5 }, { 2, 2, 0.0f }, DirectX::XM_PIDIV4) });
    Check(!visible(), "zero thickness planar wall occludes");
    cache.Build({ Box({ 0, 0, 12 }, { 2, 2, 0.1f }) });
    Check(visible(), "wall behind target ignored");
    cache.Build({ Box({ 0, 0, -5 }, { 2, 2, 0.1f }) });
    Check(visible(), "wall behind camera ignored");
    cache.Build({ Box({ 0, 0, 0 }, { 20, 20, 20 }) });
    Check(!visible(), "camera inside occluder hides even when exit after target");
    cache.Clear();
    Check(visible(), "clear discards old map");
    cache.Build({ Box({ 0, 0, 5 }, { 2, 2, 1 }) });
    cache.Build({});
    Check(visible(), "empty replacement discards old map");

    // 多数の離れたOBBで分岐を作り、BVHの枝刈り結果を総当たり結果と照合します。
    std::vector<DirectX::BoundingOrientedBox> boxes;
    for (int x = -12; x <= 12; ++x)
    {
        for (int z = 1; z <= 12; ++z)
        {
            boxes.push_back(Box({ static_cast<float>(x * 4), 0, static_cast<float>(z * 4) },
                { 0.6f, 1.5f, 0.02f }, static_cast<float>(x + z) * 0.2f));
        }
    }
    cache.Build(boxes);
    for (int i = -160; i <= 160; ++i)
    {
        const DirectX::XMFLOAT3 target{ static_cast<float>(i) * 0.4f, 0, 35.0f };
        const auto delta = DirectX::XMLoadFloat3(&target);
        const float length = DirectX::XMVectorGetX(DirectX::XMVector3Length(delta));
        const auto direction = DirectX::XMVector3Normalize(delta);
        bool reference = false;
        for (const auto& box : boxes)
        {
            float distance = 0;
            reference |= box.Intersects(DirectX::XMVectorZero(), direction, distance) && distance <= length;
        }
        Check(cache.IsOccluded(camera, target) == reference, "BVH equals brute force");
    }
    TestWallOcclusion();
    std::cout << checks << " visibility checks passed\n";
    return 0;
}
