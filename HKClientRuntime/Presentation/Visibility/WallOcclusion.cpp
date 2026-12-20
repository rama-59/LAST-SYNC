#include "WallOcclusion.h"

#include <algorithm>
#include <cmath>
#include <utility>

using namespace DirectX;

namespace
{
    /** @brief NaNや無限大を遮蔽判定の入力から外します。 */
    bool Finite(const XMFLOAT3& p)
    {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
    }
}

// 外接箱だけでは穴や透明部分を表せないため、呼び出し側は中身まで不透明な箱だけを登録します。
void WallOcclusion::Build(std::vector<BoundingOrientedBox> walls)
{
    constexpr float inset = 0.002f;
    std::erase_if(walls, [](const auto& b) {
        return !Finite(b.Center) || !Finite(b.Extents) || !(b.Extents.x > inset && b.Extents.y > inset &&
            b.Extents.z > inset) || !(std::abs(XMVectorGetX(XMQuaternionLengthSq(XMLoadFloat4(&b.Orientation))) - 1.f) < 1.e-5f);
    });
    for (auto& b : walls)
    {
        b.Extents.x -= inset; b.Extents.y -= inset; b.Extents.z -= inset;
    }
    StaticBoxTree::Build(std::move(walls));
}

// 基準点に届く前の壁を安価に検索します。この結果だけでモデルを非表示にすることはありません。
bool WallOcclusion::HasWallBefore(const View& view, const XMFLOAT3& point) const
{
    const auto eye = XMLoadFloat3(&view.eye);
    const auto delta = XMVectorSubtract(XMLoadFloat3(&point), eye);
    const float length = XMVectorGetX(XMVector3Length(delta));
    if (!Finite(view.eye) || !std::isfinite(length) || length <= 0.f) return false;
    return AnyHit(eye, XMVectorScale(delta, 1.f / length), length,
        [length](const auto&, float hit) { return hit > 0.f && hit < length; });
}

// 近・遠クリップ面に触れる物体や不正なカメラは通常描画へ戻します。
bool WallOcclusion::Hides(const View& view, const BoundingBox& bounds) const
{
    if (Empty() || !Finite(view.eye) || !Finite(view.forward) || !Finite(bounds.Center) || !Finite(bounds.Extents) ||
        !(view.nearPlane > 0.f && view.farPlane > view.nearPlane) ||
        bounds.Extents.x < 0 || bounds.Extents.y < 0 || bounds.Extents.z < 0) return false;
    const auto f = XMLoadFloat3(&view.forward);
    if (!(std::abs(XMVectorGetX(XMVector3LengthSq(f)) - 1.f) < 1.e-4f)) return false;
    BoundingBox expanded = bounds;
    expanded.Extents.x += .005f; expanded.Extents.y += .005f; expanded.Extents.z += .005f;
    const float depth = XMVectorGetX(XMVector3Dot(XMVectorSubtract(XMLoadFloat3(&bounds.Center), XMLoadFloat3(&view.eye)), f));
    const float span = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&expanded.Extents), XMVectorAbs(f)));
    if (!(depth - span > view.nearPlane && depth + span < view.farPlane)) return false;
    return Covers(view, expanded, expanded, 3);
}

// 中心を通る線分でBVHを探索し、同じ箱が8頂点すべてを手前で隠すことを確認します。
// 凸な遮蔽物が作る影も凸なので、8本が別々の壁に当たるだけの場合と異なり、頂点の間に穴は残りません。
bool WallOcclusion::Covers(const View& view, const BoundingBox& whole, const BoundingBox& part, unsigned splits) const
{
    const auto eye = XMLoadFloat3(&view.eye);
    const auto f = XMLoadFloat3(&view.forward);
    const auto delta = XMVectorSubtract(XMLoadFloat3(&part.Center), eye);
    const float length = XMVectorGetX(XMVector3Length(delta));
    if (!(length > 0.f && std::isfinite(length))) return false;
    const auto direction = XMVectorScale(delta, 1.f / length);
    bool partial = false;
    const bool covered = AnyHit(eye, direction, length, [&](const BoundingOrientedBox& wall, float centerHit)
    {
        // 自分自身、カメラを含む壁、対象と交わる壁には依存しません。
        if (!(centerHit > 0.f && centerHit < length) || wall.Intersects(whole)) return false;
        partial = true;
        XMFLOAT3 corners[BoundingBox::CORNER_COUNT];
        part.GetCorners(corners);
        for (const auto& corner : corners)
        {
            const auto ray = XMVectorSubtract(XMLoadFloat3(&corner), eye);
            const float distance = XMVectorGetX(XMVector3Length(ray));
            const auto unit = XMVectorScale(ray, 1.f / distance);
            float hit;
            if (!wall.Intersects(eye, unit, hit)) return false;
            const float axial = XMVectorGetX(XMVector3Dot(unit, f));
            const float z = distance * axial;
            // 深度バッファの丸めと奥行きクリップを考慮し、交点と対象が実質同一深度なら残します。
            if (!(hit * axial > view.nearPlane + .001f &&
                (distance - hit) * axial > .005f + 2.e-7f * z * z / view.nearPlane)) return false;
        }
        return true;
    });
    if (covered || !partial || !splits) return covered;

    BoundingBox a = part, b = part;
    // 平面をまたぐ領域を半分ずつ検証します。分割の上限に達しても不確実な部分は描画します。
    const int axis = part.Extents.x >= part.Extents.y && part.Extents.x >= part.Extents.z ? 0 :
        (part.Extents.y >= part.Extents.z ? 1 : 2);
    float XMFLOAT3::* field = axis == 0 ? &XMFLOAT3::x : axis == 1 ? &XMFLOAT3::y : &XMFLOAT3::z;
    const float half = part.Extents.*field * .5f;
    a.Extents.*field = b.Extents.*field = half;
    a.Center.*field -= half; b.Center.*field += half;
    return Covers(view, whole, a, splits - 1) && Covers(view, whole, b, splits - 1);
}
