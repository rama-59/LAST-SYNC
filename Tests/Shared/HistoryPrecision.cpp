#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "HKGameShared/World/LagCompensation.h"
#include "HKGameShared/Physics/PlayerBody.h"

namespace
{
    void Require(bool _isValid, const char* _message)
    {
        if (!_isValid)
        {
            throw std::runtime_error(_message);
        }
    }

    void CheckHistory(std::uint32_t _tick)
    {
        PlayerHistory history;
        history.Record(1, {_tick, {0, 0, 5}, 0, 1, true});
        history.Record(1, {_tick + 2, {4, 0, 5}, 0, 1, true});
        const double queryTick = static_cast<double>(_tick) + 0.5;
        PlayerHistorySample sample;
        Require(history.SampleAt(1, queryTick, sample), "History sample missing");
        const auto visibleHit = LagCompensation::RaycastPlayers(
            {1, 0, 0}, {0, 0, 1}, 10, history, queryTick, 2);
        const auto trailingHit = LagCompensation::RaycastPlayers(
            {0, 0, 0}, {0, 0, 1}, 10, history, queryTick, 2);
        std::cout << "tick=" << _tick << " sampledX=" << sample.m_position.x
            << " visibleHit=" << visibleHit.m_isHit
            << " trailingHit=" << trailingHit.m_isHit << '\n';
        Require(std::abs(sample.m_position.x - 1.0f) < 0.0001f,
            "Historical position must preserve the fractional query tick");
        Require(visibleHit.m_isHit && visibleHit.m_targetClientId == 1,
            "Ray through the requested historical position must hit");
        Require(!trailingHit.m_isHit, "Ray behind the requested position must miss");
        Require(!history.SampleAt(1, std::numeric_limits<double>::quiet_NaN(), sample),
            "Non-finite history time accepted");
        Require(history.SampleAt(1, static_cast<double>(_tick) - 10.0, sample)
            && sample.m_position.x == 0.0f, "Old history clamp changed");
        Require(history.SampleAt(1, static_cast<double>(_tick) + 10.0, sample)
            && sample.m_position.x == 4.0f, "New history clamp changed");

        // Respawn boundaries must select a side rather than interpolate across lives.
        history.Record(1, {_tick + 4, {8, 0, 5}, 0, 2, true});
        Require(history.SampleAt(1, static_cast<double>(_tick) + 2.5, sample)
            && sample.m_position.x == 4.0f && sample.m_spawnEpoch == 1,
            "History interpolated across a respawn boundary");
    }
}

int main()
{
    PlayerBody::Reset();
    int failures = 0;
    for (std::uint32_t tick : {1000u, 16777217u, 25830379u, 4000000001u})
    {
        try { CheckHistory(tick); }
        catch (const std::exception& error)
        {
            ++failures;
            std::cerr << "History tick=" << tick << ": " << error.what() << '\n';
        }
    }
    std::cout << "History precision failures=" << failures << '\n';
    if (failures == 0)
    {
        return 0;
    }
    return 1;
}
