#include "PlayerStateComponent.h"

#include "06-World/GameObject.h"

/** @brief 更新不要な状態保持Componentを生成します。 */
// Component自身の更新を無効にし、SimulationやSnapshot適用側から状態を更新できるようにします。
PlayerStateComponent::PlayerStateComponent()
{
    SetEnabled(false);
}

/** @brief Player状態を取得します。 */
// Component内のPlayerStateを参照で返し、呼び出し側のconst指定に応じて変更可否を分けます。
PlayerState& PlayerStateComponent::GetState()
{
    return m_state;
}

/** @brief Player状態を取得します。 */
// Component内のPlayerStateを参照で返し、呼び出し側のconst指定に応じて変更可否を分けます。
const PlayerState& PlayerStateComponent::GetState() const
{
    return m_state;
}

/** @brief Player状態が有効か確認します。 */
// 初期化時に立て、解除時に下ろす有効フラグを返します。
bool PlayerStateComponent::IsActive() const
{
    return m_isActive;
}

/** @brief Player状態の有効状態を設定します。 */
// 指定したフラグを保存し、GetPlayerStateなどで状態を利用できるかを切り替えます。
void PlayerStateComponent::SetActive(bool _isActive)
{
    m_isActive = _isActive;
}

/** @brief GameObjectのPlayer状態を初期化します。 */
// 不正ID・初期化済みを除外し、必要ならComponentを追加して状態と移動を初期化し、ClientIdと有効フラグを設定します。
bool InitializePlayerState(GameObject& _object, ClientId _clientId)
{
    // 無効なClientIdではPlayer状態を作成しません。
    if (!IsValidClientId(_clientId))
    {
        return false;
    }

    PlayerStateComponent* component = _object.GetComponent<PlayerStateComponent>();

    // 有効なPlayer状態の重複初期化を拒否します。
    if (component != nullptr && component->IsActive())
    {
        return false;
    }

    if (component == nullptr)
    {
        component = _object.AddComponent<PlayerStateComponent>();
    }
    if (component == nullptr)
    {
        return false;
    }

    // 再利用時も以前の状態を残さず初期値から開始します。
    component->GetState() = {};
    component->GetState().m_clientIdValue = _clientId;
    _object.GetKinematicMotionState() = {};
    component->SetActive(true);
    return true;
}

/** @brief GameObjectのPlayer状態を解除します。 */
// 移動状態を初期化し、Componentが存在すれば無効にしてプレイヤーとしての参照対象から外します。
void ClearPlayerState(GameObject& _object)
{
    // Componentの有無にかかわらずObject固有の移動状態を初期化します。
    _object.GetKinematicMotionState() = {};

    PlayerStateComponent* component = _object.GetComponent<PlayerStateComponent>();
    if (component != nullptr)
    {
        component->SetActive(false);
    }
}

/** @brief GameObjectが有効なPlayer状態を持つか確認します。 */
// PlayerStateComponentが存在し、かつ有効フラグが立っているかを返します。
bool HasPlayerState(const GameObject& _object)
{
    const PlayerStateComponent* component = _object.GetComponent<PlayerStateComponent>();
    return component != nullptr && component->IsActive();
}

/** @brief 有効なPlayer状態を取得します。 */
// Componentが存在して有効なら内部状態へのポインタを返し、それ以外はnullptrを返します。
PlayerState* GetPlayerState(GameObject& _object)
{
    PlayerStateComponent* component = _object.GetComponent<PlayerStateComponent>();
    if (component != nullptr && component->IsActive())
    {
        return &component->GetState();
    }
    return nullptr;
}

/** @brief 有効なPlayer状態を読み取り専用で取得します。 */
// Componentが存在して有効なら内部状態へのポインタを返し、それ以外はnullptrを返します。
const PlayerState* GetPlayerState(const GameObject& _object)
{
    const PlayerStateComponent* component = _object.GetComponent<PlayerStateComponent>();
    if (component != nullptr && component->IsActive())
    {
        return &component->GetState();
    }
    return nullptr;
}

/** @brief 対象GameObject固有の移動状態を取得します。 */
// GameObjectが保持するKinematicMotionStateを参照で返します。
PlayerMotionState& GetPlayerMotionState(GameObject& _object)
{
    return _object.GetKinematicMotionState();
}

/** @brief 移動状態を読み取り専用で取得します。 */
// GameObjectが保持するKinematicMotionStateを参照で返します。
const PlayerMotionState& GetPlayerMotionState(const GameObject& _object)
{
    return _object.GetKinematicMotionState();
}
