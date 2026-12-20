#pragma once

#include "11-Component/Component.h"
#include "CollisionLayer.h"

class Collider3DComponent : public Component
{
public:
	/**
	 * @brief CollisionSystem3DへColliderを登録します。
	 */
    void OnStart() override;

	/**
	 * @brief CollisionSystem3DからColliderを登録解除します。
	 */
    void OnDestroy() override;

	/**
	 * @brief レイヤーを設定します。
	 * @param[in] _layer 設定する衝突レイヤーです。
	 */
    void SetCollisionLayer(COLLISION_LAYER _layer);

	/**
	 * @brief レイヤーを取得します。
	 * @return 現在の衝突レイヤーです。
	 */
    COLLISION_LAYER GetCollisionLayer() const;

	/**
	* @brief トリガー判定かを設定します。
	* @param[in] _isTrigger trueなら押し戻しを行わないトリガーとして扱います。
	*/
    void SetIsTrigger(bool _isTrigger);

	/**
	* @brief トリガー判定かを取得します。
	* @return トリガー判定ならtrueを返します。
	*/
    bool IsTrigger() const;

	/**
	 * @brief 物理押し戻しで動かないColliderかを設定します。
	 * @param[in] _isStatic trueなら衝突時に所有GameObjectを動かしません。
	 */
    void SetIsStatic(bool _isStatic);

	/**
	 * @brief 物理押し戻しで動かないColliderかを取得します。
	 * @return 静的Colliderならtrueを返します。
	 */
	bool IsStatic() const;

	/**
	 * @brief Raycastだけへ参加するColliderかを設定します。
	 * @param[in] _isQueryOnly trueの場合はFixedUpdateのColliderペア列挙から除外します。
	 */
    void SetIsQueryOnly(bool _isQueryOnly);

	/**
	 * @brief Raycastだけへ参加するColliderかを取得します。
	 * @return Raycast専用Colliderの場合はtrueを返します。
	 */
    bool IsQueryOnly() const;

private:
    COLLISION_LAYER m_layer = COLLISION_LAYER::DEFAULT;
    bool m_isTrigger = false;
    bool m_isStatic = false;
    bool m_isQueryOnly = false;
};
