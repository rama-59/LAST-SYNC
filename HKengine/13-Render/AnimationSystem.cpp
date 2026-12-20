#include "AnimationSystem.h"

#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"
#include "11-Component/02-Renderer/ModelRendererComponent.h"

// GameWorld内のスキンモデルを描画フレーム単位で更新する関数
void AnimationSystem::Update(GameWorld& _world, float _deltaTime) const
{
    _world.ForEachObject(
        [_deltaTime](GameObject& _object)
        {
            ModelRendererComponent* renderer = _object.GetComponent<ModelRendererComponent>();
            if (renderer != nullptr && renderer->IsEnabled())
            {
                renderer->AdvanceAnimation(_deltaTime);
            }
        });
}
