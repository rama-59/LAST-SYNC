#include "Collider3DComponent.h"

#include "06-World/GameWorld.h"

/**
 * @brief CollisionSystem3DへColliderを登録します。
 */
void Collider3DComponent::OnStart()
{
    GameWorld* world = GetWorld();

    if (world == nullptr)
    {
        return;
    }

    world->CollisionSystem().Register(this);
}

/**
 * @brief CollisionSystem3DからColliderを登録解除します。
 */
void Collider3DComponent::OnDestroy()
{
    GameWorld* world = GetWorld();

    if (world == nullptr)
    {
        return;
    }

    world->CollisionSystem().Unregister(this);
}

/**
 * @brief レイヤーを設定します。
 * @param[in] _layer 設定する衝突レイヤーです。
 */
void Collider3DComponent::SetCollisionLayer(COLLISION_LAYER _layer)
{
    m_layer = _layer;
}

/**
 * @brief レイヤーを取得します。
 * @return 現在の衝突レイヤーです。
 */
COLLISION_LAYER Collider3DComponent::GetCollisionLayer() const
{
    return m_layer;
}

/**
 * @brief トリガー判定かを設定します。
 * @param[in] _isTrigger trueなら押し戻しを行わないトリガーとして扱います。
 */
void Collider3DComponent::SetIsTrigger(bool _isTrigger)
{
    m_isTrigger = _isTrigger;
}

/**
 * @brief トリガー判定かを取得します。
 * @return トリガー判定ならtrueを返します。
 */
bool Collider3DComponent::IsTrigger() const
{
    return m_isTrigger;
}

/**
 * @brief 物理押し戻しで動かないColliderかを設定します。
 * @param[in] _isStatic trueなら衝突時に所有GameObjectを動かしません。
 */
void Collider3DComponent::SetIsStatic(bool _isStatic)
{
    m_isStatic = _isStatic;
}

/**
 * @brief 物理押し戻しで動かないColliderかを取得します。
 * @return 静的Colliderならtrueを返します。
 */
bool Collider3DComponent::IsStatic() const
{
    return m_isStatic;
}

/**
 * @brief Raycastだけへ参加するColliderかを設定します。
 * @param[in] _isQueryOnly trueの場合はFixedUpdateのColliderペア列挙から除外します。
 */
void Collider3DComponent::SetIsQueryOnly(bool _isQueryOnly)
{
    m_isQueryOnly = _isQueryOnly;
}

/**
 * @brief Raycastだけへ参加するColliderかを取得します。
 * @return Raycast専用Colliderの場合はtrueを返します。
 */
bool Collider3DComponent::IsQueryOnly() const
{
    return m_isQueryOnly;
}
