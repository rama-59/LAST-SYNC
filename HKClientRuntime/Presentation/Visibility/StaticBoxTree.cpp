#include "StaticBoxTree.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
    /** @brief OBBを包含するワールドAABBを計算します。 @param[in] _box 対象です。 @return 包含AABBです。 */
    DirectX::BoundingBox GetWorldBounds(const DirectX::BoundingOrientedBox& _box)
    {
        DirectX::XMFLOAT3 corners[8];
        _box.GetCorners(corners);
        DirectX::BoundingBox bounds;
        DirectX::BoundingBox::CreateFromPoints(bounds, 8, corners, sizeof(corners[0]));
        return bounds;
    }

    /** @brief 指定軸の座標を返します。 @param[in] _point 座標です。 @param[in] _axis 軸です。 @return 座標値です。 */
    float GetAxis(const DirectX::XMFLOAT3& _point, int _axis)
    {
        return _axis == 0 ? _point.x : (_axis == 1 ? _point.y : _point.z);
    }
}

/** @brief キャッシュを新しい可視形状へ交換します。 @param[in] _boxes 可視形状です。 */
void StaticBoxTree::Build(std::vector<DirectX::BoundingOrientedBox> _boxes)
{
    Clear();
    m_boxes = std::move(_boxes);
    if (!m_boxes.empty())
    {
        m_nodes.reserve(m_boxes.size() * 2);
        BuildNode(0, m_boxes.size());
    }
}

/** @brief 前マップの形状と探索木を破棄します。 */
void StaticBoxTree::Clear()
{
    m_boxes.clear();
    m_nodes.clear();
}

/** @brief 最大幅の軸で形状を二分します。 @param[in] _begin 先頭です。 @param[in] _end 終端です。 @return ノード番号です。 */
std::size_t StaticBoxTree::BuildNode(std::size_t _begin, std::size_t _end)
{
    const std::size_t index = m_nodes.size();
    m_nodes.emplace_back();
    DirectX::BoundingBox bounds = GetWorldBounds(m_boxes[_begin]);
    for (std::size_t i = _begin + 1; i < _end; ++i)
    {
        DirectX::BoundingBox::CreateMerged(bounds, bounds, GetWorldBounds(m_boxes[i]));
    }
    m_nodes[index].m_bounds = bounds;
    if (_end - _begin <= 4)
    {
        m_nodes[index].m_begin = _begin;
        m_nodes[index].m_count = _end - _begin;
        return index;
    }
    const int axis = bounds.Extents.x >= bounds.Extents.y && bounds.Extents.x >= bounds.Extents.z
        ? 0 : (bounds.Extents.y >= bounds.Extents.z ? 1 : 2);
    const std::size_t middle = _begin + (_end - _begin) / 2;
    std::nth_element(m_boxes.begin() + _begin, m_boxes.begin() + middle, m_boxes.begin() + _end,
        [axis](const auto& _a, const auto& _b) { return GetAxis(_a.Center, axis) < GetAxis(_b.Center, axis); });
    const std::size_t left = BuildNode(_begin, middle);
    const std::size_t right = BuildNode(middle, _end);
    m_nodes[index].m_left = left;
    m_nodes[index].m_right = right;
    return index;
}
