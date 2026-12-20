#include "GameWorld.h"

#include <algorithm>
#include <utility>

// 初期化・テスト用の即時生成関数
GameObject* GameWorld::CreateObject()
{
    const ObjectId id = GenerateObjectId();

    return CreateObjectImmediate(id);
}

// 実行時用の生成リクエスト関数
ObjectId GameWorld::CreateObjectRequest(CreateObjectSetupFunc _setupFunc)
{
    const ObjectId id = GenerateObjectId();

    CreateObjectRequestInfo request;
    request.m_id = id;
    request.m_setupFunc = std::move(_setupFunc);

    m_createRequests.emplace_back(std::move(request));

    return id;
}

// 生成リクエストをまとめて処理する関数
bool GameWorld::CancelCreateObjectRequest(ObjectId _id)
{
    const auto removedCount = std::erase_if(
        m_createRequests,
        [_id](const auto& _request)
        {
            return _request.m_id == _id;
        });
    return removedCount != 0;
}

void GameWorld::CreateObjectProcess()
{
    if (m_createRequests.empty())
    {
        return;
    }

    // 初期化処理が追加した生成予約は、次回の処理へ回します。
    std::vector<CreateObjectRequestInfo> processingRequests = std::move(m_createRequests);
    m_createRequests.clear();

    for (auto& request : processingRequests)
    {
        GameObject* object = CreateObjectImmediate(request.m_id);

        if (object == nullptr)
        {
            continue;
        }

        if (request.m_setupFunc)
        {
            request.m_setupFunc(*object);
        }
    }
}

// 指定したIDのオブジェクトを取得する関数
GameObject* GameWorld::FindObject(ObjectId _id)
{
    if (!IsValidObjectId(_id))
    {
        return nullptr;
    }

    auto it = m_objectMap.find(_id);

    if (it == m_objectMap.end())
    {
        return nullptr;
    }

    GameObject* object = it->second;

    if (object == nullptr || object->IsDestroyRequested())
    {
        return nullptr;
    }

    return object;
}

// 指定したIDのオブジェクトを取得する関数
const GameObject* GameWorld::FindObject(ObjectId _id) const
{
    if (!IsValidObjectId(_id))
    {
        return nullptr;
    }

    auto it = m_objectMap.find(_id);

    if (it == m_objectMap.end())
    {
        return nullptr;
    }

    const GameObject* object = it->second;

    if (object == nullptr || object->IsDestroyRequested())
    {
        return nullptr;
    }

    return object;
}

// 指定したIDのオブジェクトが存在するかを確認する関数
bool GameWorld::ExistsObject(ObjectId _id) const
{
    return FindObject(_id) != nullptr;
}

// 全オブジェクトを固定更新する関数
void GameWorld::FixedUpdate(float _fixedDeltaTime)
{
    if (m_updateListDirty)
    {
        RefreshObjectUpdateLists();
    }

    const std::size_t objectCount = m_fixedUpdateObjects.size();

    for (std::size_t index = 0; index < objectCount; ++index)
    {
        GameObject* object = m_fixedUpdateObjects[index];

        if (object == nullptr)
        {
            continue;
        }

        if (object->IsDestroyRequested())
        {
            continue;
        }

        object->FixedUpdate(_fixedDeltaTime);
    }
}

// 全オブジェクトを更新する関数
void GameWorld::Update(float _deltaTime)
{
    if (m_updateListDirty)
    {
        RefreshObjectUpdateLists();
    }

    const std::size_t objectCount = m_updateObjects.size();

    for (std::size_t index = 0; index < objectCount; ++index)
    {
        GameObject* object = m_updateObjects[index];

        if (object == nullptr)
        {
            continue;
        }

        if (object->IsDestroyRequested())
        {
            continue;
        }

        object->Update(_deltaTime);
    }
}

// オブジェクト破棄のリクエストを追加する関数
void GameWorld::DestroyObjectRequest(ObjectId _id)
{
    if (!IsValidObjectId(_id))
    {
        return;
    }

    auto it = m_objectMap.find(_id);

    if (it == m_objectMap.end() || it->second == nullptr)
    {
        return;
    }

    it->second->MarkDestroyRequested();
    m_destroyRequestIds.insert(_id);
    m_updateListDirty = true;
}

void GameWorld::DestroyObject(ObjectId _id)
{
    DestroyObjectRequest(_id);
}

// オブジェクト破棄のリクエストを処理する関数
void GameWorld::DestroyObjectProcess()
{
    if (m_destroyRequestIds.empty())
    {
        return;
    }

    const std::unordered_set<ObjectId> processingRequestIds = std::move(m_destroyRequestIds);
    m_destroyRequestIds.clear();

    m_objects.erase(
        std::remove_if(
            m_objects.begin(),
            m_objects.end(),
            [&](const std::unique_ptr<GameObject>& _object)
            {
                if (_object == nullptr)
                {
                    return true;
                }

                if (processingRequestIds.find(_object->GetId()) == processingRequestIds.end())
                {
                    return false;
                }

                CleanupDestroyingObject(_object.get());
                return true;
            }
        ),
        m_objects.end()
    );

    m_updateListDirty = true;
}

// オブジェクトIDを生成する関数
ObjectId GameWorld::GenerateObjectId()
{
    return m_nextObjectId++;
}

// 指定IDで即時生成する内部関数
GameObject* GameWorld::CreateObjectImmediate(ObjectId _id)
{
    if (!IsValidObjectId(_id))
    {
        return nullptr;
    }

    if (m_objectMap.find(_id) != m_objectMap.end())
    {
        return nullptr;
    }

    auto object = std::make_unique<GameObject>(_id, this);
    GameObject* rawPtr = object.get();

    m_objectMap.emplace(_id, rawPtr);
    m_objects.emplace_back(std::move(object));
    m_updateListDirty = true;

    return rawPtr;
}


// 指定IDのオブジェクトの固定更新を有効化・無効化する関数
void GameWorld::SetFixedUpdateEnabled(ObjectId _id, bool _enabled)
{
    GameObject* object = FindObject(_id);

    if (object == nullptr || object->m_fixedUpdateEnabled == _enabled)
    {
        return;
    }

    object->m_fixedUpdateEnabled = _enabled;
    NotifyUpdateListDirty();
}

std::size_t GameWorld::GetObjectCount() const
{
    return m_objects.size();
}

std::size_t GameWorld::GetCreateRequestCount() const
{
    return m_createRequests.size();
}

std::size_t GameWorld::GetDestroyRequestCount() const
{
    return m_destroyRequestIds.size();
}

std::size_t GameWorld::GetUpdateObjectCount() const
{
    return m_updateObjects.size();
}

std::size_t GameWorld::GetFixedUpdateObjectCount() const
{
    return m_fixedUpdateObjects.size();
}

void GameWorld::ForEachObject(const std::function<void(const GameObject&)>& _func) const
{
    if (!_func)
    {
        return;
    }

    for (const auto& object : m_objects)
    {
        if (object == nullptr)
        {
            continue;
        }

        _func(*object);
    }
}

void GameWorld::ForEachObject(const std::function<void(GameObject&)>& _func)
{
    if (!_func)
    {
        return;
    }
    for (const auto& object : m_objects)
    {
        if (object != nullptr)
        {
            _func(*object);
        }
    }
}

void GameWorld::NotifyUpdateListDirty()
{
    m_updateListDirty = true;
}

CollisionSystem3D& GameWorld::CollisionSystem()
{
    return m_collisionSystem;
}

const CollisionSystem3D& GameWorld::CollisionSystem() const
{
    return m_collisionSystem;
}

void GameWorld::RefreshObjectUpdateLists()
{
    m_updateObjects.clear();
    m_fixedUpdateObjects.clear();

    for (const auto& object : m_objects)
    {
        if (object == nullptr || object->IsDestroyRequested())
        {
            continue;
        }

        if (object->IsUpdateEnabled())
        {
            m_updateObjects.emplace_back(object.get());
        }

        if (object->IsFixedUpdateEnabled())
        {
            m_fixedUpdateObjects.emplace_back(object.get());
        }
    }

    m_updateListDirty = false;
}

void GameWorld::CleanupDestroyingObject(GameObject* _object)
{
    if (_object == nullptr)
    {
        return;
    }

    const ObjectId id = _object->GetId();

    m_collisionSystem.UnregisterByOwner(_object);
    _object->DestroyLifecycle();

    m_objectMap.erase(id);

    m_updateObjects.erase(
        std::remove(m_updateObjects.begin(), m_updateObjects.end(), _object),
        m_updateObjects.end()
    );

    m_fixedUpdateObjects.erase(
        std::remove(m_fixedUpdateObjects.begin(), m_fixedUpdateObjects.end(), _object),
        m_fixedUpdateObjects.end()
    );
}
