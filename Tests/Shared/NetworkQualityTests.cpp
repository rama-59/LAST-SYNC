// 通常HUDの通信状態表示に使う計算を、画面や通信なしで検証します。
#include "HKClientRuntime/Network/Connection/NetworkQuality.h"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace
{
    void Require(bool _condition, const char* _message)
    {
        if (!_condition)
        {
            std::cerr << "FAIL " << _message << std::endl;
            std::exit(1);
        }
    }

    bool Near(float _left, float _right)
    {
        return std::fabs(_left - _right) < 0.01f;
    }
}

int main()
{
    SnapshotLossWindow window;
    Require(Near(window.GetLossPercent(), 0.0f), "empty window");
    window.Update(0.0, 0, 0);
    window.Update(0.5, 0, 0);
    Require(Near(window.GetLossPercent(), 0.0f), "no observation");
    window.Update(1.0, 20, 0);
    Require(Near(window.GetLossPercent(), 0.0f), "no loss");
    window.Update(2.0, 36, 4);
    Require(Near(window.GetLossPercent(), 10.0f), "ten percent");

    // 欠損から5秒以上たつと、期間内の受信だけで計算します。
    window.Update(4.0, 76, 4);
    window.Update(6.0, 116, 4);
    window.Update(8.0, 156, 4);
    Require(Near(window.GetLossPercent(), 0.0f), "old loss expired");

    // 再接続で累積値が戻っても、負の値や100%超を出しません。
    window.Update(9.0, 2, 0);
    Require(Near(window.GetLossPercent(), 0.0f), "counter reset");
    window.Update(10.0, 11, 1);
    Require(Near(window.GetLossPercent(), 10.0f), "after reset");

    Require(ClassifyNetworkQuality(79.0f, 9.0f, 0.9f) == NETWORK_QUALITY::GOOD, "good");
    Require(ClassifyNetworkQuality(80.0f, 0.0f, 0.0f) == NETWORK_QUALITY::FAIR, "rtt boundary");
    Require(ClassifyNetworkQuality(0.0f, 0.0f, 1.0f) == NETWORK_QUALITY::FAIR, "loss boundary");
    Require(ClassifyNetworkQuality(150.0f, 0.0f, 0.0f) == NETWORK_QUALITY::POOR, "poor rtt");
    Require(ClassifyNetworkQuality(0.0f, 30.0f, 0.0f) == NETWORK_QUALITY::POOR, "poor jitter");
    Require(ClassifyNetworkQuality(0.0f, 0.0f, 5.0f) == NETWORK_QUALITY::POOR, "poor loss");

    Require(FormatNetworkStatus(std::nullopt, 0.0f) == "PING -- ms / LOSS 0.0%", "no rtt text");
    Require(FormatNetworkStatus(42.0f, 2.5f) == "PING 42 ms / LOSS 2.5%", "text");

    std::cout << "PASS network quality: loss window, thresholds, text" << std::endl;
    return 0;
}
