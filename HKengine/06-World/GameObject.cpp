#include "GameObject.h"

#include "GameWorld.h"
#include "09-Collision/CollisionPrimitive3D.h"

GameObject::GameObject(ObjectId _id, GameWorld* _ownerWorld)
    : m_id(_id)
	, m_ownerWorld(_ownerWorld)
{}

// 同期用のTransform情報を作る関数
// 指定Tick・自分のObjectId・現在の正式Transformをまとめ、送信用Snapshotの要素として返します。
TransformSnapshot GameObject::CreateTransformSnapshot(std::uint32_t _tick) const
{
    TransformSnapshot snapshot;
    snapshot.m_tick = _tick;
    snapshot.m_objectId = m_id;
    snapshot.m_transform = m_transform;

    return snapshot;
}

GameObject::~GameObject()
{
    DestroyLifecycle();
}

ObjectId GameObject::GetId() const
{
    return m_id;
}

GameWorld* GameObject::GetWorld() const
{
    return m_ownerWorld;
}

void GameObject::SetName(const std::string& _name)
{
    m_name = _name;
}

const std::string& GameObject::GetName() const
{
    return m_name;
}

Transform& GameObject::GetTransform()
{
    return m_transform;
}

const Transform& GameObject::GetTransform() const
{
    return m_transform;
}

// 描画に使用するTransformを取得する関数
// 描画専用値が設定済みならその値、未設定なら正式Transformを返します。
const Transform& GameObject::GetRenderTransform() const
{
    if (m_renderTransform.has_value())
    {
        return m_renderTransform.value();
    }
    return m_transform;
}

// 描画専用Transformを設定する関数
// 渡された値を描画専用領域へ保存し、描画時にその値を使うよう切り替えます。
void GameObject::SetRenderTransform(const Transform& _transform)
{
    m_renderTransform = _transform;
}

// 描画専用Transformを解除する関数
// 描画専用値を解除し、以後のGetRenderTransformで正式Transformを返すようにします。
void GameObject::ClearRenderTransform()
{
    m_renderTransform.reset();
}

/** @brief 描画用Transformの上書き有無を確認します。 */
bool GameObject::HasRenderTransformOverride() const
{
    return m_renderTransform.has_value();
}

/** @brief Object固有の移動物理状態を取得します。 */
KinematicMotionState3D& GameObject::GetKinematicMotionState()
{
    return m_kinematicMotionState;
}

/** @brief Object固有の移動物理状態を読み取り専用で取得します。 */
const KinematicMotionState3D& GameObject::GetKinematicMotionState() const
{
    return m_kinematicMotionState;
}

/**
 * @brief このGameObjectをネットワークで複製する対象にするか設定します。
 * @details Snapshot収集側が確認する同期対象フラグを保存します。
 * @param[in] _isReplicationEnabled 複製する場合はtrue、固定マップなど除外する場合はfalseです。
 */
void GameObject::SetReplicationEnabled(bool _isReplicationEnabled)
{
    m_isReplicationEnabled = _isReplicationEnabled;
}

/**
 * @brief このGameObjectがネットワークで複製する対象か確認します。
 * @details SetReplicationEnabledで設定した同期対象フラグを返します。
 * @return 複製する場合はtrueです。
 */
bool GameObject::IsReplicationEnabled() const
{
    return m_isReplicationEnabled;
}

void GameObject::FixedUpdate(float _fixedDeltaTime)
{
    if (m_isDestroyed || m_isDestroyRequested)
    {
        return;
    }

    const std::size_t componentCount = m_components.size();

    for (std::size_t index = 0; index < componentCount; ++index)
    {
        if (m_isDestroyRequested)
        {
            break;
        }

        Component* component = m_components[index].get();

        if (component == nullptr || !component->IsEnabled())
        {
            continue;
        }

        component->FixedUpdate(_fixedDeltaTime);
    }
}

void GameObject::Update(float _deltaTime)
{
    if (m_isDestroyed || m_isDestroyRequested)
    {
        return;
    }

    const std::size_t componentCount = m_components.size();

    for (std::size_t index = 0; index < componentCount; ++index)
    {
        if (m_isDestroyRequested)
        {
            break;
        }

        Component* component = m_components[index].get();

        if (component == nullptr || !component->IsEnabled())
        {
            continue;
        }

        component->Update(_deltaTime);
    }
}

void GameObject::Destroy()
{
    if (m_isDestroyRequested)
    {
        return;
    }

    m_isDestroyRequested = true;

	if (m_ownerWorld != nullptr)
	{
		m_ownerWorld->DestroyObjectRequest(m_id);
	}
}

void GameObject::DestroyLifecycle()
{
    if (m_isDestroyed)
    {
        return;
    }

    m_isDestroyed = true;
    m_isDestroyRequested = true;

    const std::size_t componentCount = m_components.size();

    for (std::size_t index = 0; index < componentCount; ++index)
    {
        if (m_components[index] == nullptr)
        {
            continue;
        }

        m_components[index]->DestroyLifecycle();
    }
}

bool GameObject::IsDestroyRequested() const
{
    return m_isDestroyRequested;
}


void GameObject::SetUpdateEnabled(bool _enabled)
{
    if (m_updateEnabled == _enabled)
    {
        return;
    }

    m_updateEnabled = _enabled;

    if (m_ownerWorld == nullptr)
    {
        return;
    }

    m_ownerWorld->NotifyUpdateListDirty();
}

bool GameObject::IsUpdateEnabled() const
{
    return m_updateEnabled;
}

void GameObject::SetFixedUpdateEnabled(bool _enabled)
{
    if (m_fixedUpdateEnabled == _enabled)
    {
        return;
    }

    m_fixedUpdateEnabled = _enabled;

    if (m_ownerWorld == nullptr)
    {
        return;
    }

    m_ownerWorld->NotifyUpdateListDirty();
}

bool GameObject::IsFixedUpdateEnabled() const
{
    return m_fixedUpdateEnabled;
}

void GameObject::NotifyCollision(Collider3DComponent* _self, Collider3DComponent* _other, const CollisionResult3D& _result)
{
    if (m_isDestroyed || m_isDestroyRequested)
    {
        return;
    }

    for (auto& component : m_components)
    {
        if (component == nullptr || !component->IsEnabled())
        {
            continue;
        }

        component->OnCollision(_self, _other, _result);
    }
}

void GameObject::MarkDestroyRequested()
{
    m_isDestroyRequested = true;
}
