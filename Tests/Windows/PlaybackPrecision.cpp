#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "06-World/GameWorld.h"
#include "HKClientRuntime/Network/Replication/Snapshot/SnapshotApplier.h"
#include "HKClientRuntime/Presentation/Player/Animation/PlayerActionQueue.h"

namespace
{
    void Require(bool _isValid, const char* _message)
    {
        if (!_isValid)
        {
            throw std::runtime_error(_message);
        }
    }

    void CheckPlayback(std::uint32_t _startTick, int _framesPerSecond)
    {
        GameWorld world;
        SnapshotApplier applier;
        applier.SetRemoteInterpolationSettings(100, 2.5f);
        WorldSnapshot snapshot;
        snapshot.m_tick = _startTick;
        Require(applier.Apply(world, snapshot), "Initial snapshot rejected");
        const double initialTick = applier.GetPlaybackTick();
        // Continuous 60 Hz delivery, independent of rendering frequency.
        for (int frame = 1; frame <= _framesPerSecond * 3; ++frame)
        {
            snapshot.m_tick = _startTick + frame * 60 / _framesPerSecond;
            applier.Apply(world, snapshot);
            applier.UpdateInterpolation(world, 1.0f / _framesPerSecond);
        }
        const double advancedTicks = applier.GetPlaybackTick() - initialTick;
        std::cout << "tick=" << _startTick << " fps=" << _framesPerSecond
            << " advanced=" << advancedTicks
            << " delay=" << applier.GetPlaybackDelayTicks() << '\n';
        Require(std::abs(advancedTicks - 180.0) < 0.01,
            "Playback clock must advance 180 ticks in three seconds");
        Require(std::abs(applier.GetPlaybackDelayTicks() - 6.0f) < 0.01f,
            "Continuous delivery must preserve the configured playback delay");

        // Invalid frame intervals must not change playback; loss extrapolation is bounded.
        const double beforeInvalid = applier.GetPlaybackTick();
        applier.UpdateInterpolation(world, std::numeric_limits<float>::quiet_NaN());
        applier.UpdateInterpolation(world, -1.0f);
        Require(applier.GetPlaybackTick() == beforeInvalid, "Invalid delta changed playback");
        applier.UpdateInterpolation(world, 1.0f);
        Require(std::abs(applier.GetPlaybackTick() - (snapshot.m_tick + 6.0)) < 0.001,
            "Extrapolation exceeded its six tick limit");
    }

    // 20 Hz・揺らぎ2 msの安定回線では、遅延が目標へ縮み、再生位置は飛ばずに追従することを確かめます。
    void CheckAdaptiveDelay(std::uint32_t _startTick)
    {
        constexpr float JITTER_SECONDS = 0.002f;
        const float expectedTarget = AdaptiveInterpolationDelay::ComputeTargetSeconds(JITTER_SECONDS);
        Require(expectedTarget == 0.040f, "Stable playback must target 40 ms");
        Require(std::abs(AdaptiveInterpolationDelay::ComputeTargetSeconds(0.010f) - (0.030f + 1.0f / 60.0f)) < 0.00001f,
            "Unexpected jitter multiplier or safety margin");
        Require(AdaptiveInterpolationDelay::ComputeTargetSeconds(1.0f) == 0.2f,
            "Adaptive target exceeded its maximum");
        Require(AdaptiveInterpolationDelay::ComputeTargetSeconds(-0.01f) == 0.2f
            && AdaptiveInterpolationDelay::ComputeTargetSeconds(std::numeric_limits<float>::quiet_NaN()) == 0.2f,
            "Invalid jitter must select the safe maximum");

        GameWorld world;
        SnapshotApplier applier;
        applier.SetRemoteInterpolationSettings(100, 2.5f);
        applier.SetAdaptiveDelayEnabled(true);
        Require(std::abs(applier.GetEffectiveDelaySeconds() - 0.1f) < 0.0001f, "Adaptive delay must start from server delay");
        WorldSnapshot snapshot;
        snapshot.m_tick = _startTick;
        Require(applier.Apply(world, snapshot), "Initial snapshot rejected");

        constexpr int FPS = 120;
        double previousTick = applier.GetPlaybackTick();
        for (int frame = 1; frame <= FPS * 20; ++frame)
        {
            // 3 Tickごとに1件届く20 Hz送信を、描画フレームとは独立に再現します。
            const std::uint32_t serverTick = _startTick + static_cast<std::uint32_t>(frame * 60 / FPS);
            if (serverTick % 3 == 0 && serverTick != snapshot.m_tick)
            {
                snapshot.m_tick = serverTick;
                applier.Apply(world, snapshot);
            }
            applier.UpdateAdaptiveDelay(JITTER_SECONDS, 1.0f / FPS);
            applier.UpdateInterpolation(world, 1.0f / FPS);
            const double advance = applier.GetPlaybackTick() - previousTick;
            // 通常は0.5 Tick/フレーム。自動調整中も±10%を超えて飛んだり戻ったりしないことを確認します。
            Require(advance >= 0.45 - 0.0001 && advance <= 0.55 + 0.0001, "Adaptive playback jumped");
            previousTick = applier.GetPlaybackTick();
        }
        Require(std::abs(applier.GetEffectiveDelaySeconds() - expectedTarget) < 0.002f,
            "Adaptive delay did not converge to its target");
        // 受信時刻の段差(最大3 Tick)を含めても、再生遅延が目標付近に収まることを確認します。
        const float delayTicks = applier.GetPlaybackDelayTicks();
        Require(delayTicks > expectedTarget * 60.0f - 3.5f && delayTicks < expectedTarget * 60.0f + 0.5f,
            "Playback did not follow the adaptive delay");

        applier.SetAdaptiveDelayEnabled(false);
        Require(std::abs(applier.GetEffectiveDelaySeconds() - 0.1f) < 0.0001f, "Disabling must restore server delay");
    }

    void CheckActionTiming(std::uint32_t _tick)
    {
        PlayerActionQueue queue;
        PlayerActionEvent event;
        event.m_serverTick = _tick;
        queue.Enqueue(event);
        PlayerActionEvent result;
        Require(!queue.TryPopReady(static_cast<double>(_tick) - 0.25, result),
            "Future action played early after rounding an absolute tick");
        Require(queue.TryPopReady(static_cast<double>(_tick), result),
            "Action did not play at its exact tick");
        queue.Enqueue(event);
        Require(!queue.TryPopReady(static_cast<double>(_tick) + 60.25, result)
            && queue.GetSize() == 0, "Expired action was not discarded");
    }

    void CheckRenderedState(std::uint32_t _tick)
    {
        GameWorld world;
        SnapshotApplier applier;
        applier.SetRemoteInterpolationSettings(0, 0.0f);
        WorldSnapshot snapshot;
        snapshot.m_tick = _tick;
        PlayerStateSnapshot player;
        player.m_objectIdValue = 1;
        player.m_clientIdValue = 1;
        player.m_aimYawDegrees = 178.0f;
        player.m_aimPitchDegrees = -4.0f;
        snapshot.m_players.push_back(player);
        Require(applier.Apply(world, snapshot), "Initial player snapshot rejected");
        const ObjectId localId = applier.FindLocalObject(1);
        GameObject* object = world.FindObject(localId);
        Require(object != nullptr, "Player object missing");
        snapshot.m_tick += 2;
        snapshot.m_players.front().m_position.x = 0.2f;
        snapshot.m_players.front().m_aimYawDegrees = -178.0f;
        snapshot.m_players.front().m_aimPitchDegrees = 4.0f;
        snapshot.m_players.front().m_isGrounded = true;
        Require(applier.Apply(world, snapshot), "Second player snapshot rejected");
        for (int frame = 1; frame <= 4; ++frame)
        {
            applier.UpdateInterpolation(world, 1.0f / 120.0f);
            Require(std::abs(object->GetRenderTransform().m_position.x - frame * 0.05f) < 0.0001f,
                "Rendered transform lost sub-tick interpolation precision");
            // 観戦の照準が位置と同じ時刻を使い、180度の境界を短い側へ通ることを確認します。
            float yaw = 0.0f, pitch = 0.0f;
            Require(applier.TryGetPlaybackPlayerAim(player.m_clientIdValue, yaw, pitch),
                "Spectator aim missing");
            Require(std::abs(std::remainder(yaw - (178.0f + frame), 360.0f)) < 0.0001f &&
                std::abs(pitch - (-4.0f + 2.0f * frame)) < 0.0001f,
                "Spectator aim did not follow the rendered position timeline");
            PlayerMotionState motion;
            Require(applier.TryGetPlaybackPlayerMotion(localId, motion), "Player motion missing");
            Require(motion.m_isGrounded == (frame == 4),
                "Discrete motion changed before the next snapshot tick");
        }
        applier.SetRemoteInterpolationSettings(25, 0.0f);
        applier.UpdateInterpolation(world, 1.0f / 120.0f);
        Require(std::abs(applier.GetPlaybackTick() - (_tick + 0.5)) < 0.0001,
            "Changing interpolation settings lost fractional ticks");
        applier.Clear(world);
        Require(applier.GetPlaybackTick() == 0.0 && applier.GetSnapshotHistoryCount() == 0,
            "Reconnect reset retained the previous clock");
    }
}

int main()
{
    int failures = 0;
    for (std::uint32_t tick : {1000u, 16777217u, 25830379u, 4000000001u})
    {
        for (int fps : {30, 60, 120, 240, 360})
        {
            try { CheckPlayback(tick, fps); }
            catch (const std::exception& error)
            {
                ++failures;
                std::cerr << error.what() << '\n';
            }
        }
        try { CheckAdaptiveDelay(tick); }
        catch (const std::exception& error)
        {
            ++failures;
            std::cerr << "Adaptive tick=" << tick << ": " << error.what() << '\n';
        }
        try { CheckActionTiming(tick); }
        catch (const std::exception& error)
        {
            ++failures;
            std::cerr << "Action tick=" << tick << ": " << error.what() << '\n';
        }
        try { CheckRenderedState(tick); }
        catch (const std::exception& error)
        {
            ++failures;
            std::cerr << "Render tick=" << tick << ": " << error.what() << '\n';
        }
    }
    std::cout << "Playback precision failures=" << failures << '\n';
    if (failures == 0)
    {
        return 0;
    }
    return 1;
}
