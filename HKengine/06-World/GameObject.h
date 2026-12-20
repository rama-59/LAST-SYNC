#pragma once

#include <type_traits>
#include <utility>
#include <vector>
#include <string>
#include <memory>
#include <optional>

#include "01-Core/ObjectId.h"
#include "11-Component/Component.h"
#include "KinematicMotionState3D.h"
#include "Transform.h"
#include "TransformSnapshot.h"

class GameWorld;
class Collider3DComponent;
struct CollisionResult3D;

/**
 * @brief ゲーム内の1つのオブジェクトを表すクラスです。
 */
class GameObject
{
public:
    /**
     * @brief GameObjectを生成します。
     * @param[in] _id このGameObjectに割り当てるIDです。
     * @param[in] _ownerWorld 所属するGameWorldです。
     */
    explicit GameObject(ObjectId _id, GameWorld* _ownerWorld);

	/**
	 *@brief 指定ティックでのTransformSnapshotを作成します。
	 * @details 指定Tick・自分のObjectId・現在の正式Transformをまとめ、送信用Snapshotの要素として返します。
	 * @param[in] _tick スナップショットを取得するティックです。
	 * @return 作成したTransformSnapshotを返します。
	 */
    TransformSnapshot CreateTransformSnapshot(std::uint32_t _tick) const;

    /**
     * @brief GameObjectを破棄します。
     */
    ~GameObject();

    /**
     * @brief このGameObjectのIDを取得します。
     * @return オブジェクトIDを返します。
     */
    ObjectId GetId() const;

    /**
     * @brief このGameObjectが所属するGameWorldを取得します。
     * @return 所属するGameWorldへのポインタを返します。
     */
    GameWorld* GetWorld() const;

    /**
     * @brief GameObject名を設定します。
     * @param[in] _name 設定する名前です。
     */
    void SetName(const std::string& _name);

    /**
     * @brief GameObject名を取得します。
     * @return GameObject名への参照を返します。
     */
    const std::string& GetName() const;

    /**
     * @brief Transformを取得します。
     * @return 変更可能なTransformへの参照を返します。
     */
    Transform& GetTransform();

    /**
     * @brief Transformを読み取り専用で取得します。
     * @return 読み取り専用のTransformへの参照を返します。
     */
    const Transform& GetTransform() const;

    /**
     * @brief 描画に使用するTransformを取得します。
     * @details 描画専用値が設定済みならその値、未設定なら正式Transformを返します。
     * @return 描画用Transformが設定済みならその値、未設定なら正式Transformを返します。
     */
    const Transform& GetRenderTransform() const;

    /**
     * @brief 描画専用Transformを設定します。
     * @details 渡された値を描画専用領域へ保存し、描画時にその値を使うよう切り替えます。
     * @param[in] _transform 描画に使用するTransformです。
     */
    void SetRenderTransform(const Transform& _transform);

    /**
     * @brief 描画専用Transformを解除して正式Transformを描画に使用します。
     * @details 描画専用値を解除し、以後のGetRenderTransformで正式Transformを返すようにします。
     */
    void ClearRenderTransform();

    /**
     * @brief 描画用Transform上書きの有無を確認します。
     * @return 描画用Transformを設定済みの場合はtrueです。
     */
    bool HasRenderTransformOverride() const;

    /**
     * @brief Object固有の移動物理状態を取得します。
     * @return 変更可能な移動物理状態への参照を返します。
     */
    KinematicMotionState3D& GetKinematicMotionState();

    /**
     * @brief Object固有の移動物理状態を取得します。
     * @return 読み取り専用の移動物理状態への参照を返します。
     */
    const KinematicMotionState3D& GetKinematicMotionState() const;

    /**
     * @brief このGameObjectをネットワークで複製する対象にするか設定します。
     * @details Snapshot収集側が確認する同期対象フラグを保存します。
     * @param[in] _isReplicationEnabled 複製する場合はtrue、固定マップなど除外する場合はfalseです。
     */
    void SetReplicationEnabled(bool _isReplicationEnabled);

    /**
     * @brief このGameObjectがネットワークで複製する対象か確認します。
     * @details SetReplicationEnabledで設定した同期対象フラグを返します。
     * @return 複製する場合はtrueです。
     */
    bool IsReplicationEnabled() const;

    /**
     * @brief アタッチされたComponentを固定更新します。
     * @param[in] _fixedDeltaTime 固定更新の経過時間です。
     */
    void FixedUpdate(float _fixedDeltaTime);

    /**
     * @brief アタッチされたComponentをフレーム更新します。
     * @param[in] _deltaTime 前回フレームからの経過時間です。
     */
    void Update(float _deltaTime);

    /**
     * @brief このGameObjectの破棄を所属GameWorldへリクエストします。
     */
    void Destroy();

    /**
     * @brief 破棄ライフサイクルを実行します。
     */
    void DestroyLifecycle();

    /**
     * @brief このGameObjectに破棄リクエストが出ているかを確認します。
     * @return 破棄リクエスト中ならtrueを返します。
     */
    bool IsDestroyRequested() const;

	/**
	 * @brief このGameObjectの更新を有効にします。
	 * @param[in] _enabled 有効にする場合はtrue、無効にする場合はfalseです。
	 */
    void SetUpdateEnabled(bool _enabled);

	/**
	 * @brief このGameObjectの更新が有効かを確認します。
	 * @return 有効ならtrueを返します。
	 */
    bool IsUpdateEnabled() const;

	/**
	 * @brief このGameObjectの固定更新を有効にします。
	 * @param[in] _enabled 有効にする場合はtrue、無効にする場合はfalseです。
	 */
    void SetFixedUpdateEnabled(bool _enabled);
	/**
	 * @brief このGameObjectの固定更新が有効かを確認します。
	 * @return 有効ならtrueを返します。
	 */
    bool IsFixedUpdateEnabled() const;

    /**
     * @brief 衝突したComponentへ詳細結果付きで通知します。
     * @param[in] _self 自分側のColliderです。
     * @param[in] _other 相手側のColliderです。
     * @param[in] _result 衝突結果です。
     */
    void NotifyCollision(Collider3DComponent* _self, Collider3DComponent* _other, const CollisionResult3D& _result);


    /**
     * @brief Componentを生成してこのGameObjectへ追加します。
     * @tparam T 追加するComponent型です。
     * @tparam Args Component生成に渡す引数型です。
     * @param[in] _args Component生成に渡す引数です。
     * @return 追加したComponentへのポインタを返します。破棄リクエスト中はnullptrを返します。
     */
    template<class T, class... Args>
    T* AddComponent(Args&&... _args)
    {
        static_assert(std::is_base_of_v<Component, T>, "T must derive from Component.");

        if (m_isDestroyRequested || m_isDestroyed)
        {
            return nullptr;
        }

        auto component = std::make_unique<T>(std::forward<Args>(_args)...);
        T* rawPtr = component.get();

        rawPtr->SetOwner(this);
        m_components.emplace_back(std::move(component));

        rawPtr->StartLifecycle();

        return rawPtr;
    }

    /**
     * @brief 指定型のComponentを取得します。
     * @tparam T 取得するComponent型です。
     * @return 見つかったComponentへのポインタを返します。存在しない場合はnullptrを返します。
     */
    template<class T>
    T* GetComponent()
    {
        static_assert(std::is_base_of_v<Component, T>, "T must derive from Component.");

        for (auto& component : m_components)
        {
            T* result = dynamic_cast<T*>(component.get());
            if (result != nullptr)
            {
                return result;
            }
        }

        return nullptr;
    }

    /**
     * @brief 指定型のComponentを読み取り専用で取得します。
     * @tparam T 取得するComponent型です。
     * @return 見つかったComponentへのポインタを返します。存在しない場合はnullptrを返します。
     */
    template<class T>
    const T* GetComponent() const
    {
        static_assert(std::is_base_of_v<Component, T>, "T must derive from Component.");

        for (const auto& component : m_components)
        {
            const T* result = dynamic_cast<const T*>(component.get());

            if (result != nullptr)
            {
                return result;
            }
        }

        return nullptr;
    }

private:
    /**
     * @brief このGameObjectを破棄リクエスト済みに設定します。
     */
    void MarkDestroyRequested();

private:
    ObjectId m_id; //!< このGameObjectのIDです。
    std::string m_name; //!< このGameObjectの名前です。
    Transform m_transform; //!< 位置、姿勢、スケール情報です。
    std::optional<Transform> m_renderTransform; //!< Snapshot補間後の描画専用Transformです。
    KinematicMotionState3D m_kinematicMotionState; //!< Object固有の移動物理状態です。
    bool m_isReplicationEnabled = true; //!< ネットワークで複製する場合はtrueです。
    GameWorld* m_ownerWorld = nullptr; //!< 所属するGameWorldです。
    std::vector<std::unique_ptr<Component>> m_components; //!< アタッチされたComponent一覧です。
    bool m_isDestroyRequested = false; //!< 破棄リクエスト済みならtrueです。
    bool m_isDestroyed = false; //!< 破棄ライフサイクル実行済みならtrueです。
    bool m_updateEnabled = true; //!< フレーム更新対象ならtrueです。
    bool m_fixedUpdateEnabled = true; //!< 固定更新対象ならtrueです。

    friend class GameWorld;
};

