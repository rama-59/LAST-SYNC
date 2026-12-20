#include "CollisionShape3D.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace
{
constexpr float EPSILON = 0.00001f;

/** @brief 点を原点中心Boxへクランプします。 */
Vector3 ClampBox(const Vector3 &_point, const Vector3 &_halfExtents)
{
    return Vector3{(std::clamp)(_point.x, -_halfExtents.x, _halfExtents.x),
                   (std::clamp)(_point.y, -_halfExtents.y, _halfExtents.y),
                   (std::clamp)(_point.z, -_halfExtents.z, _halfExtents.z)};
}

/** @brief 線分と原点中心Boxの最近接点を求めます。 */
float ClosestPointsSegmentBox(const Vector3 &_start, const Vector3 &_end, const Vector3 &_halfExtents,
                              Vector3 &_segmentPoint, Vector3 &_boxPoint)
{
    const Vector3 direction = _end - _start;
    std::array<float, 8> points{0.0f, 1.0f};
    std::size_t count = 2;
    const float starts[] = {_start.x, _start.y, _start.z};
    const float directions[] = {direction.x, direction.y, direction.z};
    const float extents[] = {_halfExtents.x, _halfExtents.y, _halfExtents.z};
    for (int axis = 0; axis < 3; ++axis)
    {
        if (std::fabs(directions[axis]) <= EPSILON)
        {
            continue;
        }
        for (float boundary : {-extents[axis], extents[axis]})
        {
            const float ratio = (boundary - starts[axis]) / directions[axis];
            if (ratio > 0.0f && ratio < 1.0f)
            {
                points[count++] = ratio;
            }
        }
    }
    std::sort(points.begin(), points.begin() + count);
    float bestDistance = (std::numeric_limits<float>::max)();
    float bestRatio = 0.0f;
    const auto evaluate = [&](float _ratio) {
        const Vector3 current = _start + direction * _ratio;
        const float distance = Vector3::DistanceSquared(current, ClampBox(current, _halfExtents));
        if (distance < bestDistance)
        {
            bestDistance = distance;
            bestRatio = _ratio;
        }
    };
    for (std::size_t index = 0; index + 1 < count; ++index)
    {
        const float first = points[index];
        const float last = points[index + 1];
        const float middle = (first + last) * 0.5f;
        const Vector3 middlePoint = _start + direction * middle;
        const float values[] = {middlePoint.x, middlePoint.y, middlePoint.z};
        float a = 0.0f;
        float b = 0.0f;
        for (int axis = 0; axis < 3; ++axis)
        {
            if (values[axis] < -extents[axis])
            {
                a += directions[axis] * directions[axis];
                b += directions[axis] * (starts[axis] + extents[axis]);
            }
            else if (values[axis] > extents[axis])
            {
                a += directions[axis] * directions[axis];
                b += directions[axis] * (starts[axis] - extents[axis]);
            }
        }
        evaluate(first);
        evaluate(last);
        if (a > EPSILON)
        {
            evaluate((std::clamp)(-b / a, first, last));
        }
    }
    _segmentPoint = _start + direction * bestRatio;
    _boxPoint = ClampBox(_segmentPoint, _halfExtents);
    return bestDistance;
}

struct SupportPoint
{
    Vector3 m_point;
    Vector3 m_cubePoint;
    Vector3 m_cylinderPoint;
};

/** @brief CubeとCylinderのMinkowski差分上の支持点を取得します。 */
SupportPoint GetSupport(const Vector3 &_cubeCenter, const Quaternion &_cubeRotation, const Vector3 &_extents,
                        const Vector3 &_cylinderCenter, float _radius, float _halfHeight, const Vector3 &_direction)
{
    const Vector3 axes[] = {Vector3::Transform(Vector3{1, 0, 0}, _cubeRotation),
                            Vector3::Transform(Vector3{0, 1, 0}, _cubeRotation),
                            Vector3::Transform(Vector3{0, 0, 1}, _cubeRotation)};
    const float lengths[] = {_extents.x, _extents.y, _extents.z};
    Vector3 cubePoint = _cubeCenter;
    for (int index = 0; index < 3; ++index)
    {
        float signedLength = -lengths[index];
        if (_direction.Dot(axes[index]) >= 0.0f)
        {
            signedLength = lengths[index];
        }
        cubePoint += axes[index] * signedLength;
    }
    const Vector3 opposite = -_direction;
    const float radialLength = std::sqrt(opposite.x * opposite.x + opposite.z * opposite.z);
    float capHeight = -_halfHeight;
    if (opposite.y >= 0.0f)
    {
        capHeight = _halfHeight;
    }
    Vector3 cylinderPoint = _cylinderCenter + Vector3{0.0f, capHeight, 0.0f};
    if (radialLength > EPSILON)
    {
        cylinderPoint += Vector3{opposite.x / radialLength * _radius, 0.0f, opposite.z / radialLength * _radius};
    }
    return SupportPoint{cubePoint - cylinderPoint, cubePoint, cylinderPoint};
}

/** @brief 直線Simplexから原点へ向かう探索方向を更新します。 */
bool HandleLine(std::vector<SupportPoint> &_simplex, Vector3 &_direction)
{
    const Vector3 a = _simplex[0].m_point;
    const Vector3 ab = _simplex[1].m_point - a;
    const Vector3 ao = -a;
    if (ab.Dot(ao) > 0.0f)
    {
        _direction = ab.Cross(ao).Cross(ab);
        if (_direction.LengthSquared() <= EPSILON * EPSILON)
        {
            // 原点が直線上にある場合は、直線に垂直な方向へ探索を続けます。
            _direction = Vector3{-ab.y, ab.x, 0.0f};
        }
    }
    else
    {
        _simplex.resize(1);
        _direction = ao;
    }
    return false;
}

/** @brief 三角形Simplexから原点へ向かう探索方向を更新します。 */
bool HandleTriangle(std::vector<SupportPoint> &_simplex, Vector3 &_direction)
{
    const Vector3 a = _simplex[0].m_point;
    const Vector3 ab = _simplex[1].m_point - a;
    const Vector3 ac = _simplex[2].m_point - a;
    const Vector3 ao = -a;
    Vector3 normal = ab.Cross(ac);
    if (normal.Cross(ac).Dot(ao) > 0.0f)
    {
        _simplex.erase(_simplex.begin() + 1);
        return HandleLine(_simplex, _direction);
    }
    if (ab.Cross(normal).Dot(ao) > 0.0f)
    {
        _simplex.resize(2);
        return HandleLine(_simplex, _direction);
    }
    if (normal.Dot(ao) > 0.0f)
    {
        _direction = normal;
    }
    else
    {
        std::swap(_simplex[1], _simplex[2]);
        _direction = -normal;
    }
    return false;
}

/** @brief 四面体Simplexが原点を含むかを判定します。 */
bool HandleTetrahedron(std::vector<SupportPoint> &_simplex, Vector3 &_direction)
{
    const Vector3 a = _simplex[0].m_point;
    const Vector3 ao = -a;
    const auto checkFace = [&](int _first, int _second, int _opposite) -> bool {
        Vector3 normal = (_simplex[_first].m_point - a).Cross(_simplex[_second].m_point - a);
        if (normal.Dot(_simplex[_opposite].m_point - a) > 0.0f)
        {
            normal = -normal;
        }
        if (normal.Dot(ao) > 0.0f)
        {
            const SupportPoint b = _simplex[_first];
            const SupportPoint c = _simplex[_second];
            _simplex = {_simplex[0], b, c};
            _direction = normal;
            return true;
        }
        return false;
    };
    if (checkFace(1, 2, 3))
    {
        return false;
    }
    if (checkFace(2, 3, 1))
    {
        return false;
    }
    if (checkFace(3, 1, 2))
    {
        return false;
    }
    return true;
}

/** @brief GJKでCubeとCylinderの交差Simplexを作成します。 */
bool BuildIntersectionSimplex(const Vector3 &_cubeCenter, const Quaternion &_cubeRotation, const Vector3 &_extents,
                              const Vector3 &_cylinderCenter, float _radius, float _halfHeight,
                              std::vector<SupportPoint> &_simplex, float _scale)
{
    Vector3 direction = _cylinderCenter - _cubeCenter;
    if (direction.LengthSquared() <= EPSILON * EPSILON)
    {
        direction = Vector3{1, 0, 0};
    }
    _simplex.push_back(GetSupport(_cubeCenter, _cubeRotation, _extents, _cylinderCenter, _radius, _halfHeight, direction));
    direction = -_simplex[0].m_point;
    const float epsilon = EPSILON * _scale;
    for (int iteration = 0; iteration < 32; ++iteration)
    {
        if (direction.LengthSquared() <= epsilon * epsilon)
        {
            return false;
        }
        SupportPoint point =
            GetSupport(_cubeCenter, _cubeRotation, _extents, _cylinderCenter, _radius, _halfHeight, direction);
        if (point.m_point.Dot(direction) <= epsilon)
        {
            return false;
        }
        _simplex.insert(_simplex.begin(), point);
        // 点数に応じて線分・三角形・四面体の判定へ進みます。
        bool isHit = false;
        if (_simplex.size() == 2)
        {
            isHit = HandleLine(_simplex, direction);
        }
        else if (_simplex.size() == 3)
        {
            isHit = HandleTriangle(_simplex, direction);
        }
        else
        {
            isHit = HandleTetrahedron(_simplex, direction);
        }
        if (isHit)
        {
            return true;
        }
    }
    return false;
}

struct EpaFace
{
    int m_a;
    int m_b;
    int m_c;
    Vector3 m_normal;
    float m_distance;
};
/** @brief EPA面を原点から外向きへ作成します。 */
bool MakeFace(const std::vector<SupportPoint> &_points, int _a, int _b, int _c, EpaFace &_face)
{
    Vector3 normal = (_points[_b].m_point - _points[_a].m_point).Cross(_points[_c].m_point - _points[_a].m_point);
    if (normal.LengthSquared() <= EPSILON * EPSILON)
    {
        return false;
    }
    normal.Normalize();
    float distance = normal.Dot(_points[_a].m_point);
    if (distance < 0.0f)
    {
        std::swap(_b, _c);
        normal = -normal;
        distance = -distance;
    }
    _face = EpaFace{_a, _b, _c, normal, distance};
    return true;
}
} // namespace

bool CollisionShape3D::CheckObbCapsule(const Vector3 &_cubeCenter, const Quaternion &_cubeRotation,
                                       const Vector3 &_cubeHalfExtents, const Vector3 &_capsuleCenter,
                                       float _capsuleRadius, float _capsuleSegmentHalfLength, CollisionResult3D &_result)
{
    Quaternion inverse;
    _cubeRotation.Inverse(inverse);
    const Vector3 bottom =
        Vector3::Transform(_capsuleCenter + Vector3{0.0f, -_capsuleSegmentHalfLength, 0.0f} - _cubeCenter, inverse);
    const Vector3 top =
        Vector3::Transform(_capsuleCenter + Vector3{0.0f, _capsuleSegmentHalfLength, 0.0f} - _cubeCenter, inverse);
    Vector3 segmentPoint;
    Vector3 boxPoint;
    const float distanceSquared = ClosestPointsSegmentBox(bottom, top, _cubeHalfExtents, segmentPoint, boxPoint);
    if (distanceSquared >= _capsuleRadius * _capsuleRadius)
    {
        return false;
    }
    Vector3 localNormal;
    float penetration = 0.0f;
    if (distanceSquared > EPSILON)
    {
        const float distance = std::sqrt(distanceSquared);
        localNormal = (boxPoint - segmentPoint) / distance;
        penetration = _capsuleRadius - distance;
    }
    else
    {
        // 最近接点が重なる場合は法線を割り算で求められないため、最も近い面を選びます。
        const Vector3 faceNormals[] = {Vector3{-1.0f, 0.0f, 0.0f}, Vector3{1.0f, 0.0f, 0.0f},
                                       Vector3{0.0f, -1.0f, 0.0f}, Vector3{0.0f, 1.0f, 0.0f},
                                       Vector3{0.0f, 0.0f, -1.0f}, Vector3{0.0f, 0.0f, 1.0f}};
        const float faceExtents[] = {_cubeHalfExtents.x, _cubeHalfExtents.x, _cubeHalfExtents.y,
                                     _cubeHalfExtents.y, _cubeHalfExtents.z, _cubeHalfExtents.z};
        penetration = (std::numeric_limits<float>::max)();
        for (int index = 0; index < 6; ++index)
        {
            const Vector3 faceOut = faceNormals[index];
            const float segmentMinimum = (std::min)(bottom.Dot(faceOut), top.Dot(faceOut));
            const float candidatePenetration = faceExtents[index] + _capsuleRadius - segmentMinimum;
            if (candidatePenetration < penetration)
            {
                penetration = candidatePenetration;
                localNormal = -faceOut;
            }
        }
    }
    _result.m_isHit = true;
    _result.m_normal = Vector3::Transform(localNormal, _cubeRotation);
    _result.m_normal.Normalize();
    _result.m_penetration = penetration;
    return true;
}

bool CollisionShape3D::CheckObbCylinder(const Vector3 &_cubeCenter, const Quaternion &_cubeRotation,
                                        const Vector3 &_cubeHalfExtents, const Vector3 &_cylinderCenter,
                                        float _cylinderRadius, float _cylinderHalfHeight, CollisionResult3D &_result)
{
    const float scale =
        (std::max)(1.0f, (std::max)((std::max)(_cubeHalfExtents.x, _cubeHalfExtents.y),
                                    (std::max)(_cubeHalfExtents.z, (std::max)(_cylinderRadius, _cylinderHalfHeight))));
    std::vector<SupportPoint> points;
    if (!BuildIntersectionSimplex(_cubeCenter, _cubeRotation, _cubeHalfExtents, _cylinderCenter, _cylinderRadius,
                                  _cylinderHalfHeight, points, scale))
    {
        return false;
    }
    if (points.size() != 4)
    {
        return false;
    }
    std::vector<EpaFace> faces;
    const int initial[][3] = {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}};
    for (const auto &indices : initial)
    {
        EpaFace face;
        if (!MakeFace(points, indices[0], indices[1], indices[2], face))
        {
            return false;
        }
        faces.push_back(face);
    }
    const float epsilon = EPSILON * scale;
    for (int iteration = 0; iteration < 64; ++iteration)
    {
        const auto closest =
            std::min_element(faces.begin(), faces.end(),
                             [](const EpaFace &_left, const EpaFace &_right)
                             {
                                 return _left.m_distance < _right.m_distance;
                             });
        const SupportPoint support = GetSupport(_cubeCenter, _cubeRotation, _cubeHalfExtents, _cylinderCenter,
                                                _cylinderRadius, _cylinderHalfHeight, closest->m_normal);
        const float supportDistance = support.m_point.Dot(closest->m_normal);
        bool duplicate = false;
        for (const SupportPoint &point : points)
        {
            if (Vector3::DistanceSquared(point.m_point, support.m_point) <= epsilon * epsilon)
            {
                duplicate = true;
                break;
            }
        }
        if (duplicate || supportDistance - closest->m_distance <= epsilon)
        {
            if (closest->m_distance <= epsilon)
            {
                return false;
            }
            _result.m_isHit = true;
            _result.m_normal = -closest->m_normal;
            _result.m_penetration = closest->m_distance;
            return true;
        }
        const int newIndex = static_cast<int>(points.size());
        points.push_back(support);
        std::vector<std::pair<int, int>> edges;
        for (auto face = faces.begin(); face != faces.end();)
        {
            if (face->m_normal.Dot(support.m_point - points[face->m_a].m_point) > epsilon)
            {
                const std::array<std::pair<int, int>, 3> faceEdges{
                    std::pair{face->m_a, face->m_b}, std::pair{face->m_b, face->m_c}, std::pair{face->m_c, face->m_a}};
                for (const auto &edge : faceEdges)
                {
                    const auto reverse = std::find(edges.begin(), edges.end(), std::pair{edge.second, edge.first});
                    if (reverse != edges.end())
                    {
                        // 隣接面が共有する辺は、新しい外周面の候補から取り除きます。
                        edges.erase(reverse);
                    }
                    else
                    {
                        edges.push_back(edge);
                    }
                }
                face = faces.erase(face);
            }
            else
            {
                ++face;
            }
        }
        for (const auto &edge : edges)
        {
            EpaFace face;
            if (MakeFace(points, edge.first, edge.second, newIndex, face))
            {
                faces.push_back(face);
            }
        }
        if (faces.empty())
        {
            return false;
        }
    }
    return false;
}
