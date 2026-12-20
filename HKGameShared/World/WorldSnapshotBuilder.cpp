#include "WorldSnapshotBuilder.h"

#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"
#include "PlayerStateComponent.h"

// Player以外のGameObjectからWorldSnapshotを構築します。
// 破棄予定・同期無効・プレイヤーを除くオブジェクトのTransformを集め、指定TickのSnapshotを作ります。
WorldSnapshot BuildWorldSnapshot(const GameWorld& _world, std::uint32_t _tick)
{
    WorldSnapshot snapshot;
    snapshot.m_tick = _tick;
    _world.ForEachObject([&snapshot, _tick](const GameObject& _object) {
        // プレイヤーの状態は専用の配列で送るため、ここでは一般オブジェクトだけを集めます。
        if (_object.IsDestroyRequested() || !_object.IsReplicationEnabled() || HasPlayerState(_object))
        {
            return;
        }
        snapshot.m_transforms.emplace_back(_object.CreateTransformSnapshot(_tick));
    });
    return snapshot;
}
