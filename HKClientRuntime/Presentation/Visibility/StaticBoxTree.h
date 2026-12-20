#pragma once

#include <DirectXCollision.h>
#include <vector>

/** @brief 静的な描画形状をまとめ、指定線分と重なる箱だけを調べるBVHです。 */
class StaticBoxTree
{
public:
    /** @brief マップの確定時に箱を空間分割します。 */
    void Build(std::vector<DirectX::BoundingOrientedBox> _boxes);
    /** @brief 前のマップの箱と枝を破棄します。 */
    void Clear();

protected:
    /** @brief 箱が登録されていないか確認します。 */
    bool Empty() const { return m_nodes.empty(); }

    /** @brief 有限線分に触れる箱について述語を評価し、成立した時点で終了します。 */
    template<class Visitor>
    bool AnyHit(DirectX::FXMVECTOR origin, DirectX::FXMVECTOR direction, float length, Visitor&& visit) const
    {
        return !m_nodes.empty() && VisitNode(0, origin, direction, length, visit);
    }

private:
    struct Node
    {
        DirectX::BoundingBox m_bounds;
        std::size_t m_begin = 0, m_count = 0, m_left = 0, m_right = 0;
    };
    /** @brief 箱の範囲を二分して枝の番号を返します。 */
    std::size_t BuildNode(std::size_t begin, std::size_t end);

    /** @brief 現在の枝を横切る箱だけを訪問します。始点を内包する箱は距離0で通知します。 */
    template<class Visitor>
    bool VisitNode(std::size_t index, DirectX::FXMVECTOR origin, DirectX::FXMVECTOR direction,
        float length, Visitor& visit) const
    {
        const Node& node = m_nodes[index];
        float t = 0.0f;
        if (node.m_bounds.Contains(origin) == DirectX::DISJOINT &&
            (!node.m_bounds.Intersects(origin, direction, t) || t > length)) return false;
        if (!node.m_count)
            return VisitNode(node.m_left, origin, direction, length, visit) ||
                   VisitNode(node.m_right, origin, direction, length, visit);
        for (std::size_t i = node.m_begin; i < node.m_begin + node.m_count; ++i)
        {
            const auto& box = m_boxes[i];
            if (box.Contains(origin) != DirectX::DISJOINT) t = 0.0f;
            else if (!box.Intersects(origin, direction, t) || t > length) continue;
            if (visit(box, t)) return true;
        }
        return false;
    }
    std::vector<DirectX::BoundingOrientedBox> m_boxes;
    std::vector<Node> m_nodes;
};
