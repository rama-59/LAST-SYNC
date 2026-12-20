#pragma once

#include <functional>
#include <memory>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "01-Core/ObjectId.h"
#include "09-Collision/CollisionSystem3D.h"
#include "GameObject.h"

/**
 * @brief ゲーム内のオブジェクト生成、更新、破棄を管理するクラスです。
 */
class GameWorld
{
public:
    /**
     * @brief オブジェクト生成後の初期化処理を受け取る関数型です。
     */
    using CreateObjectSetupFunc = std::function<void(GameObject&)>;

public:
    /**
     * @brief GameWorldを生成します。
     */
    GameWorld() = default;

    /**
     * @brief GameWorldを破棄します。
     */
    ~GameWorld() = default;

    /**
     * @brief GameObjectを即時生成します。
     * @return 生成したGameObjectへのポインタを返します。
     */
    GameObject* CreateObject();

    /**
     * @brief GameObjectの生成を予約します。
     * @param[in] _setupFunc 生成後に実行する初期化処理です。
     * @return 生成予約したオブジェクトIDを返します。
     */
    ObjectId CreateObjectRequest(CreateObjectSetupFunc _setupFunc = nullptr);

    /**
     * @brief 予約されたGameObject生成をまとめて処理します。
     */
    void CreateObjectProcess();
    bool CancelCreateObjectRequest(ObjectId _id);

    /**
     * @brief 指定IDのGameObjectを検索します。
     * @param[in] _id 検索するオブジェクトIDです。
     * @return 見つかったGameObjectへのポインタを返します。存在しない場合はnullptrを返します。
     */
    GameObject* FindObject(ObjectId _id);

    /**
     * @brief 指定IDのGameObjectを読み取り専用で検索します。
     * @param[in] _id 検索するオブジェクトIDです。
     * @return 見つかったGameObjectへのポインタを返します。存在しない場合はnullptrを返します。
     */
    const GameObject* FindObject(ObjectId _id) const;

    /**
     * @brief 指定IDのGameObjectが存在するかを確認します。
     * @param[in] _id 確認するオブジェクトIDです。
     * @return 存在する場合はtrueを返します。
     */
    bool ExistsObject(ObjectId _id) const;

    /**
     * @brief GameWorld内のGameObjectを固定更新します。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     */
    void FixedUpdate(float _fixedDeltaTime);

    /**
     * @brief GameWorld内のGameObjectをフレーム更新します。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     */
    void Update(float _deltaTime);

    /**
     * @brief 指定IDのGameObject破棄を予約します。
     * @param[in] _id 破棄するオブジェクトIDです。
     */
    void DestroyObjectRequest(ObjectId _id);

    /**
     * @brief 指定IDのGameObject破棄を予約します。
     * @param[in] _id 破棄するオブジェクトIDです。
     */
    void DestroyObject(ObjectId _id);

    /**
     * @brief 予約されたGameObject破棄をまとめて処理します。
     */
    void DestroyObjectProcess();

    /**
     * @brief 指定IDのGameObjectの固定更新を有効にします。
     * @param[in] _id 固定更新を制御するオブジェクトIDです。
     * @param[in] _enabled 有効にする場合はtrue、無効にする場合はfalseです。
     */
    void SetFixedUpdateEnabled(ObjectId _id, bool _enabled);

    /**
     * @brief 有効なGameObject数を取得します。
     * @return 現在保持しているGameObject数を返します。
     */
    std::size_t GetObjectCount() const;

    /**
     * @brief 生成予約中のGameObject数を取得します。
     * @return 生成予約数を返します。
     */
    std::size_t GetCreateRequestCount() const;

    /**
     * @brief 破棄予約中のGameObject数を取得します。
     * @return 破棄予約数を返します。
     */
    std::size_t GetDestroyRequestCount() const;

    /**
     * @brief フレーム更新対象のGameObject数を取得します。
     * @return フレーム更新対象数を返します。
     */
    std::size_t GetUpdateObjectCount() const;

    /**
     * @brief 固定更新対象のGameObject数を取得します。
     * @return 固定更新対象数を返します。
     */
    std::size_t GetFixedUpdateObjectCount() const;

    /**
     * @brief GameWorld内のGameObjectを読み取り専用で列挙します。
     * @param[in] _func 各GameObjectに対して実行する関数です。
     */
    void ForEachObject(const std::function<void(const GameObject&)>& _func) const;
    void ForEachObject(const std::function<void(GameObject&)>& _func);

    /**
     * @brief 更新対象リストを再構築する必要があることを通知します。
     */
    void NotifyUpdateListDirty();

    /**
     * @brief 3D衝突管理システムを取得します。
     * @return CollisionSystem3Dへの参照を返します。
     */
    CollisionSystem3D& CollisionSystem();
    const CollisionSystem3D& CollisionSystem() const;

private:
    struct CreateObjectRequestInfo
    {
        ObjectId m_id = INVALID_OBJECT_ID; //!< 生成予約されたオブジェクトIDです。
        CreateObjectSetupFunc m_setupFunc = nullptr; //!< 生成後に実行する初期化処理です。
    };

private:
    /**
     * @brief 新しいオブジェクトIDを発行します。
     * @return 発行したオブジェクトIDを返します。
     */
    ObjectId GenerateObjectId();

    /**
     * @brief 指定IDでGameObjectを即時生成します。
     * @param[in] _id 生成するGameObjectに割り当てるIDです。
     * @return 生成したGameObjectへのポインタを返します。
     */
    GameObject* CreateObjectImmediate(ObjectId _id);

	/**
	 * @brief 更新対象・固定更新対象のリストを再構築します。
	 */
    void RefreshObjectUpdateLists();
	/**
	 * @brief 破棄対象GameObjectの登録解除とライフサイクル終了処理を行います。
	 * @param[in] _object 破棄するGameObjectです。
	 */
    void CleanupDestroyingObject(GameObject* _object);

private:
    ObjectId m_nextObjectId = 1;
    CollisionSystem3D m_collisionSystem;

    std::vector<std::unique_ptr<GameObject>> m_objects;
    std::unordered_map<ObjectId, GameObject*> m_objectMap;

    std::vector<CreateObjectRequestInfo> m_createRequests;
    std::unordered_set<ObjectId> m_destroyRequestIds;

    std::vector<GameObject*> m_updateObjects;

    std::vector<GameObject*> m_fixedUpdateObjects;

    bool m_updateListDirty = true;
};
