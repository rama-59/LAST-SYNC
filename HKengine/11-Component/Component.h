#pragma once

class GameObject;
class GameWorld;
class Collider3DComponent;
struct CollisionResult3D;

/**
 * @brief GameObjectにアタッチするComponentの基底クラスです。
 */
class Component
{
public:
    /**
     * @brief Componentを生成します。
     */
    Component() = default;

    /**
     * @brief Componentを破棄します。
     */
    virtual ~Component() = default;

    /**
     * @brief Component開始時に呼び出されます。
     */
    virtual void OnStart() {}

    /**
     * @brief 固定更新時に呼び出されます。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     */
    virtual void FixedUpdate(float _fixedDeltaTime) {}

    /**
     * @brief フレーム更新時に呼び出されます。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     */
    virtual void Update(float _deltaTime) {}

    /**
     * @brief Component破棄時に呼び出されます。
     */
    virtual void OnDestroy() {}

    /**
     * @brief 衝突判定時に呼び出されます。
     * @param[in] _self 自分側のColliderです。
     * @param[in] _other 相手側のColliderです。
     */
    virtual void OnCollision(Collider3DComponent* _self, Collider3DComponent* _other) {}

    /**
     * @brief 衝突判定時に詳細結果付きで呼び出されます。
     * @param[in] _self 自分側のColliderです。
     * @param[in] _other 相手側のColliderです。
     * @param[in] _result 衝突結果です。
     */
    virtual void OnCollision(Collider3DComponent* _self, Collider3DComponent* _other, const CollisionResult3D& _result)
    {
        OnCollision(_self, _other);
    }

    /**
     * @brief Componentの有効状態を設定します。
     * @param[in] _enabled 有効にする場合はtrue、無効にする場合はfalseです。
     */
    void SetEnabled(bool _enabled);

    /**
     * @brief Componentが有効かを確認します。
     * @return 有効ならtrueを返します。
     */
    bool IsEnabled() const;

    /**
     * @brief 所有元のGameObjectを取得します。
     * @return 所有元のGameObjectへのポインタを返します。
     */
    GameObject* GetOwner();

    /**
     * @brief 所有元のGameObjectを読み取り専用で取得します。
     * @return 所有元のGameObjectへのポインタを返します。
     */
    const GameObject* GetOwner() const;

    /**
     * @brief 所属するGameWorldを取得します。
     * @return 所属するGameWorldへのポインタを返します。
     */
    GameWorld* GetWorld();

    /**
     * @brief 所属するGameWorldを読み取り専用で取得します。
     * @return 所属するGameWorldへのポインタを返します。
     */
    const GameWorld* GetWorld() const;

    /**
     * @brief 所有元のGameObjectへ破棄リクエストを送ります。
     */
    void DestroyOwner();

private:
    /**
     * @brief 所有元のGameObjectを設定します。
     * @param[in] _owner 設定する所有元GameObjectです。
     */
    void SetOwner(GameObject* _owner);

    /**
     * @brief OnStartを一度だけ実行するライフサイクル処理です。
     */
    void StartLifecycle();

    /**
     * @brief OnDestroyを一度だけ実行するライフサイクル処理です。
     */
    void DestroyLifecycle();

private:
    GameObject* m_owner = nullptr; //!< 所有元のGameObjectです。
    bool m_isStarted = false; //!< OnStart実行済みならtrueです。
    bool m_isDestroyed = false; //!< OnDestroy実行済みならtrueです。
    bool m_enabled = true; //!< 更新と衝突通知が有効ならtrueです。

    friend class GameObject;
};

