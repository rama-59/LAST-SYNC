#pragma once
#include "01-Core/ClientId.h"

#include <cstdint>

// 通信反映とローカル予測で同じ識別子・角度換算を使うための内部定数。
namespace ClientRuntimeConstants
{
    // サーバーのClientIdとは独立した、ローカル予測対象の登録キー。
    inline constexpr ClientId LOCAL_PREDICTION_CLIENT_ID = 1;
    inline constexpr float DEGREES_TO_RADIANS = 3.14159265358979323846f / 180.0f;
    // サーバーのシミュレーションTick数/秒。Snapshot送信間隔(Tick)を秒へ直すときに使います。
    inline constexpr float SERVER_TICK_RATE = 60.0f;
    // 到着の揺らぎの平滑化が落ち着くまで、補間遅延の自動調整を始めないSnapshot受信数です。
    inline constexpr std::uint64_t ADAPTIVE_DELAY_MIN_SNAPSHOT_COUNT = 30;
}
