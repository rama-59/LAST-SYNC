#include "GameCollisionLayers.h"

#include "09-Collision/CollisionSystem3D.h"

/**
 * @brief ゲーム用の衝突ルールを設定します。
 * @param[in,out] _collisionSystem 設定先の衝突システムです。
 */
void ConfigureGameCollisionRules(CollisionSystem3D& _collisionSystem)
{
    _collisionSystem.SetLayerCollision(
        GameCollisionLayer::PlayerBullet, GameCollisionLayer::PlayerBullet, false);
    _collisionSystem.SetLayerCollision(
        GameCollisionLayer::PlayerBullet, GameCollisionLayer::Player, false);
}
