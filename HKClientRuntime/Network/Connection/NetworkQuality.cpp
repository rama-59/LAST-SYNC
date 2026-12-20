#include "NetworkQuality.h"

#include <format>

NETWORK_QUALITY ClassifyNetworkQuality(float _rttMilliseconds, float _jitterMilliseconds, float _lossPercent)
{
    if (_rttMilliseconds < 80.0f && _jitterMilliseconds < 10.0f && _lossPercent < 1.0f)
    {
        return NETWORK_QUALITY::GOOD;
    }
    if (_rttMilliseconds < 150.0f && _jitterMilliseconds < 30.0f && _lossPercent < 5.0f)
    {
        return NETWORK_QUALITY::FAIR;
    }
    return NETWORK_QUALITY::POOR;
}

std::string FormatNetworkStatus(std::optional<float> _rttMilliseconds, float _lossPercent)
{
    const std::string ping = _rttMilliseconds ? std::format("{:.0f}", *_rttMilliseconds) : std::string("--");
    return std::format("PING {} ms / LOSS {:.1f}%", ping, _lossPercent);
}

void SnapshotLossWindow::Update(double _nowSeconds, std::uint64_t _receivedCount, std::uint64_t _lostCount)
{
    // 再接続で累積値や時計が戻った場合は、差分が負にならないよう最初から数え直します。
    if (!m_samples.empty() &&
        (_nowSeconds < m_latest.seconds || _receivedCount < m_latest.received || _lostCount < m_latest.lost))
    {
        Reset();
    }
    m_latest = { _nowSeconds, _receivedCount, _lostCount };
    if (m_samples.empty() || _nowSeconds - m_samples.back().seconds >= SAMPLE_INTERVAL_SECONDS)
    {
        m_samples.push_back(m_latest);
    }
    // 期間の開始時点より前の記録は、起点にする1件だけを残します。
    while (m_samples.size() > 1 && m_samples[1].seconds <= _nowSeconds - WINDOW_SECONDS)
    {
        m_samples.pop_front();
    }
}

float SnapshotLossWindow::GetLossPercent() const
{
    if (m_samples.empty())
    {
        return 0.0f;
    }
    const auto received = m_latest.received - m_samples.front().received;
    const auto lost = m_latest.lost - m_samples.front().lost;
    if (received + lost == 0)
    {
        return 0.0f;
    }
    return static_cast<float>(lost) * 100.0f / static_cast<float>(received + lost);
}

void SnapshotLossWindow::Reset()
{
    m_samples.clear();
    m_latest = {};
}
