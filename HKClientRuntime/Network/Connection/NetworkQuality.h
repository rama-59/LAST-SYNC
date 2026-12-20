#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>

/** @brief 画面表示に使う通信品質の段階です。 */
enum class NETWORK_QUALITY
{
    GOOD,
    FAIR,
    POOR,
};

/** @brief RTT・到着の揺らぎ・ロス率のすべてが基準内の段階を返します。デバッグ画面とHUDで共用します。 */
NETWORK_QUALITY ClassifyNetworkQuality(float _rttMilliseconds, float _jitterMilliseconds, float _lossPercent);

/** @brief 「PING 42 ms / LOSS 0.0%」の形へ整えます。RTT未計測ならPINGを「--」にします。 */
std::string FormatNetworkStatus(std::optional<float> _rttMilliseconds, float _lossPercent);

/**
 * @brief Snapshotの累積受信数と累積欠損数から、直近5秒のロス率を求めます。
 * @details 累積値が減った場合は接続が作り直されたとみなし、前の接続の記録を捨てます。
 */
class SnapshotLossWindow final
{
public:
    static constexpr double WINDOW_SECONDS = 5.0;
    static constexpr double SAMPLE_INTERVAL_SECONDS = 0.1;

    /** @brief 現在時刻（単調増加する秒）と累積値を記録します。 */
    void Update(double _nowSeconds, std::uint64_t _receivedCount, std::uint64_t _lostCount);
    /** @brief 直近の期間の欠損割合を百分率で返します。観測がなければ0です。 */
    float GetLossPercent() const;
    /** @brief 記録をすべて捨てます。 */
    void Reset();

private:
    struct Sample
    {
        double seconds = 0.0;
        std::uint64_t received = 0;
        std::uint64_t lost = 0;
    };

    std::deque<Sample> m_samples; //!< 古い順の記録。先頭が期間の起点です。
    Sample m_latest;
};
