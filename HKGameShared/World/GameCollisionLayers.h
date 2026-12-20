#pragma once

#include "11-Component/01-Collider/CollisionLayer.h"

class CollisionSystem3D;

/** @brief ゲームで使用する衝突レイヤーの番号を定義します。 */
namespace GameCollisionLayer
{
    inline constexpr COLLISION_LAYER Player = COLLISION_LAYER::LAYER1;
    inline constexpr COLLISION_LAYER Enemy = COLLISION_LAYER::LAYER2;
    inline constexpr COLLISION_LAYER PlayerBullet = COLLISION_LAYER::LAYER3;
    inline constexpr COLLISION_LAYER EnemyBullet = COLLISION_LAYER::LAYER4;
    inline constexpr COLLISION_LAYER Stage = COLLISION_LAYER::LAYER5;
    inline constexpr COLLISION_LAYER Trigger = COLLISION_LAYER::LAYER6;
}

/**
 * @brief ゲーム用の衝突ルールを設定します。
 * @param[in,out] _collisionSystem 設定先の衝突システムです。
 */
void ConfigureGameCollisionRules(CollisionSystem3D& _collisionSystem);
