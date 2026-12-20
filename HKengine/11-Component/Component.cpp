#include "Component.h"
#include "06-World/GameObject.h"
#include "06-World/GameWorld.h"

GameObject* Component::GetOwner()
{
    return m_owner;
}

const GameObject* Component::GetOwner() const
{
    return m_owner;
}

GameWorld* Component::GetWorld()
{
    if (m_owner == nullptr)
    {
        return nullptr;
    }

    return m_owner->GetWorld();
}

const GameWorld* Component::GetWorld() const
{
    if (m_owner == nullptr)
    {
        return nullptr;
    }

    return m_owner->GetWorld();
}

void Component::DestroyOwner()
{
    if (m_owner == nullptr)
    {
        return;
    }

    m_owner->Destroy();
}

void Component::SetEnabled(bool _enabled)
{
    m_enabled = _enabled;
}

bool Component::IsEnabled() const
{
    return m_enabled;
}

void Component::SetOwner(GameObject* _owner)
{
    m_owner = _owner;
}

void Component::StartLifecycle()
{
    if (m_isStarted)
    {
        return;
    }

    m_isStarted = true;
    OnStart();
}

void Component::DestroyLifecycle()
{
    if (m_isDestroyed)
    {
        return;
    }

    m_isDestroyed = true;
    OnDestroy();
}
