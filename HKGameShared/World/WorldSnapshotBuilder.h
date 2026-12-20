#pragma once

#include <cstdint>

#include "HKGameShared/World/WorldSnapshot.h"

class GameWorld;

/**
 * @brief GameWorldから共有WorldSnapshotを構築します。
 * @details 破棄予定・同期無効・プレイヤーを除いたオブジェクトのTransformを集め、指定TickのSnapshotへ格納します。
 * @param[in] _world 構築元のGameWorldです。
 * @param[in] _tick Snapshotの固定更新Tickです。
 * @return 構築したWorldSnapshotを返します。
 */
WorldSnapshot BuildWorldSnapshot(const GameWorld& _world, std::uint32_t _tick);
