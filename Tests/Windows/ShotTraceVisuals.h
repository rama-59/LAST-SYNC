#pragma once

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include "HKClientRuntime/Presentation/Effects/ShotTraceEffects.h"

inline void TestShotTraceVisuals()
{
    const auto require = [](bool condition, const char* message)
    {
        if (!condition) { throw std::runtime_error(message); }
    };
    using namespace std::chrono_literals;
    const auto start = ShotTraceEffects::Clock::time_point{} + 100s;
    const Vector3 camera{0, 1, -2};
    ShotTraceEffects effects;
    ShotTraceMessage shot{1, 2, 10, {-1, 1, 4}, {1, 1, 4}, SHOT_HIT_KIND::MISS};
    effects.Add(shot, start);
    const auto initial = effects.BuildVertices(camera, {0, 0, 1}, start);
    require(initial.size() == 24, "miss spawned spark or omitted ribbon");
    bool white = false;
    bool paleYellow = false;
    bool transparentEdge = false;
    for (const auto& vertex : initial)
    {
        require(vertex.m_position.x >= -1.00001f, "trace exceeded origin");
        require(vertex.m_position.x <= 1.00001f, "trace exceeded endpoint");
        require(std::abs(vertex.m_position.y - 1.0f) <= 0.01801f, "trace width too large");
        require(std::abs(vertex.m_position.z - 4.0f) < 0.00001f, "ribbon acquired box thickness");
        white |= vertex.m_color.w == 1.0f && vertex.m_color.z == 1.0f;
        paleYellow |= vertex.m_color.w > 0.0f && vertex.m_color.z < vertex.m_color.y;
        transparentEdge |= vertex.m_color.w == 0.0f;
    }
    require(white && paleYellow && transparentEdge, "missing white core / pale outer / transparent edge");
    const auto half = effects.BuildVertices(camera, {0, 0, 1}, start + 40ms);
    require(half.size() == initial.size(), "fade changed ribbon geometry count");
    for (std::size_t index = 0; index < half.size(); ++index)
    {
        require(std::abs(half[index].m_color.w - initial[index].m_color.w * 0.25f) < 0.0001f,
            "40ms fade did not reduce alpha");
    }
    require(effects.BuildVertices(camera, {0, 0, 1}, start + 80ms).empty(), "trace survived 80ms");
    require(effects.BuildVertices(camera, {0, 0, 1}, start + 1s).empty(), "trace survived a long frame stall");
    std::cout << "PASS trace: thin planar ribbon, authoritative endpoints, white/yellow/transparent edge, 40ms fade, 80ms expiry\n";

    for (const auto kind : {SHOT_HIT_KIND::MISS, SHOT_HIT_KIND::WORLD, SHOT_HIT_KIND::PLAYER})
    {
        effects.Clear();
        shot.m_kind = kind;
        effects.Add(shot, start);
        const auto vertices = effects.BuildVertices(camera, {0, 0, 1}, start);
        // 外れは射線だけ、命中は射線と火花を合わせた頂点数になる
        std::size_t expectedVertexCount = 72;
        if (kind == SHOT_HIT_KIND::MISS)
        {
            expectedVertexCount = 24;
        }
        require(vertices.size() == expectedVertexCount, "hit-kind spark gating failed");
        for (std::size_t index = 24; index < vertices.size(); ++index)
        {
            require(Vector3::Distance(vertices[index].m_position, shot.m_endpoint) < 0.06f,
                "spark appeared away from confirmed hit");
        }
        effects.Clear();
        shot.m_origin = shot.m_endpoint;
        effects.Add(shot, start);
        // 距離 0 の外れは何も描かず、命中は火花だけが残る
        std::size_t expectedZeroDistanceVertexCount = 48;
        if (kind == SHOT_HIT_KIND::MISS)
        {
            expectedZeroDistanceVertexCount = 0;
        }
        require(effects.BuildVertices(camera, {0, 0, 1}, start).size() == expectedZeroDistanceVertexCount,
            "zero-distance hit/miss behavior failed");
        shot.m_origin = {-1, 1, 4};
    }
    std::cout << "PASS impact: world/player only; miss endpoint has no spark; zero-distance hit is safe\n";

    for (const Vector3 end : {Vector3{0, 0, 100}, Vector3{0, 100, 0}, Vector3{0.0002f, 0, 0}})
    {
        shot.m_origin = {};
        shot.m_endpoint = end;
        shot.m_kind = SHOT_HIT_KIND::MISS;
        for (const Vector3 view : {Vector3{}, end, end * 0.5f, end * -1.0f})
        {
            effects.Clear();
            effects.Add(shot, start);
            const auto vertices = effects.BuildVertices(view, {}, start);
            require(vertices.size() >= 24, "parallel/short ray was lost");
            for (const auto& vertex : vertices)
            {
                require(std::isfinite(vertex.m_position.x), "non-finite x");
                require(std::isfinite(vertex.m_position.y), "non-finite y");
                require(std::isfinite(vertex.m_position.z), "non-finite z");
            }
        }
    }
    effects.Clear();
    shot.m_origin = {0, 0, 1};
    shot.m_endpoint = {0, 0, 10};
    effects.Add(shot, start);
    const auto endOn = effects.BuildVertices({}, {0, 0, 1}, start);
    require(endOn.size() == 48, "end-on trace has no visible origin cross-section");
    for (std::size_t index = 24; index < endOn.size(); ++index)
    {
        require(Vector3::Distance(endOn[index].m_position, shot.m_origin) < 0.026f,
            "end-on miss added a false impact at endpoint");
    }
    effects.Clear();
    shot.m_kind = SHOT_HIT_KIND::WORLD;
    for (std::size_t index = 0; index < 300; ++index) { effects.Add(shot, start); }
    require(effects.BuildVertices({}, {0, 0, 1}, start).size() == ShotTraceEffects::MAX_TRACES * 96,
        "maximum end-on hit geometry capacity mismatch");
    effects.Clear();
    shot.m_kind = SHOT_HIT_KIND::MISS;
    shot.m_origin = {};
    shot.m_endpoint = {0, 0, 100};
    effects.Add(shot, start);
    shot.m_shooterClientId = 3;
    effects.Add(shot, start);
    require(effects.BuildVertices(camera, {0, 0, 1}, start).size() == 48, "other shooter trace filtered");
    for (std::size_t index = 0; index < 300; ++index) { effects.Add(shot, start); }
    require(effects.BuildVertices(camera, {0, 0, 1}, start).size() == ShotTraceEffects::MAX_TRACES * 24,
        "visual queue is unbounded");
    effects.Clear();
    require(effects.BuildVertices(camera, {0, 0, 1}, start).empty(), "clear retained traces");
    shot.m_origin = {-1, 1, 4};
    shot.m_endpoint = {4, 1, 4};
    shot.m_shooterClientId = 3;
    effects.Add(shot, start);
    Vector3 displayedMuzzle{2, 1, 4};
    const auto resolveMuzzle = [&displayedMuzzle](std::uint32_t clientId, Vector3& muzzle)
    {
        if (clientId != 3)
        {
            return false;
        }
        muzzle = displayedMuzzle;
        return true;
    };
    auto adjusted = effects.BuildVertices(camera, {0, 0, 1}, start, resolveMuzzle);
    require(Vector3::Distance(adjusted[0].m_position, displayedMuzzle) < 0.02f,
        "remote trace did not start at the displayed muzzle");
    require(Vector3::Distance(adjusted[1].m_position, shot.m_endpoint) < 0.02f,
        "remote trace changed the confirmed endpoint");
    displayedMuzzle.x = 2.5f;
    adjusted = effects.BuildVertices(camera, {0, 0, 1}, start + 10ms, resolveMuzzle);
    require(Vector3::Distance(adjusted[0].m_position, displayedMuzzle) < 0.02f,
        "remote trace did not follow the displayed muzzle");
    const auto missingMuzzle = [](std::uint32_t, Vector3&) { return false; };
    const auto fallback = effects.BuildVertices(camera, {0, 0, 1}, start, missingMuzzle);
    require(Vector3::Distance(fallback[0].m_position, shot.m_origin) < 0.02f,
        "missing muzzle did not fall back to the server origin");
    effects.Clear();
    std::cout << "PASS edge cases: parallel/vertical/near/midpoint view finite; both shooters; bounded queue; clear\n";
}
