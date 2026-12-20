#pragma once

class GameWorld;

/** @brief GameWorld内のスキンモデルを描画フレーム単位で更新します。 */
class AnimationSystem
{
public:
    /** @brief 有効なModelRendererComponentの姿勢を進めます。 @param[in,out] _world 対象ワールドです。 @param[in] _deltaTime 経過秒数です。 */
    void Update(GameWorld& _world, float _deltaTime) const;
};
