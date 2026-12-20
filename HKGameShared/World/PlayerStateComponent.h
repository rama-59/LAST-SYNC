#pragma once

#include "11-Component/Component.h"
#include "HKGameShared/World/PlayerState.h"

class GameObject;

/**
 * @brief Player固有状態をGameObjectへ保持するComponentです。
 */
class PlayerStateComponent final : public Component
{
public:
    /**
     * @brief Player状態専用Componentを生成します。
     * @details 更新および衝突通知は不要なため無効状態で保持します。
     */
    PlayerStateComponent();

    /**
     * @brief Player状態を取得します。
     * @details Component内のPlayerStateを参照で返し、呼び出し側のconst指定に応じて変更可否を分けます。
     * @return 変更可能なPlayer状態への参照を返します。
     */
    PlayerState& GetState();

    /**
     * @brief Player状態を取得します。
     * @details Component内のPlayerStateを参照で返し、呼び出し側のconst指定に応じて変更可否を分けます。
     * @return 読み取り専用のPlayer状態への参照を返します。
     */
    const PlayerState& GetState() const;

    /**
     * @brief Player状態が有効か確認します。
     * @details 初期化時に立て、解除時に下ろす有効フラグを返します。
     * @return 有効なPlayer状態を保持する場合はtrueです。
     */
    bool IsActive() const;

    /**
     * @brief Player状態の有効状態を設定します。
     * @details 指定したフラグを保存し、GetPlayerStateなどで状態を利用できるかを切り替えます。
     * @param[in] _isActive 有効にする場合はtrueです。
     */
    void SetActive(bool _isActive);

private:
    PlayerState m_state; //!< サーバーが管理するPlayer状態です。
    bool m_isActive = false; //!< Player状態を有効にする場合はtrueです。
};

/**
 * @brief GameObjectへPlayer状態を初期化します。
 * @details 不正ID・初期化済みを除外し、必要ならComponentを追加して状態と移動を初期化し、ClientIdと有効フラグを設定します。
 * @param[in,out] _object 初期化対象のGameObjectです。
 * @param[in] _clientId Playerを所有するClientIdです。
 * @return 初期化できた場合はtrue、無効IDまたは初期化済みの場合はfalseです。
 */
bool InitializePlayerState(GameObject& _object, ClientId _clientId);

/**
 * @brief GameObjectからPlayer状態を解除します。
 * @details 移動状態を初期化し、Componentが存在すれば無効にしてプレイヤーとしての参照対象から外します。
 * @param[in,out] _object 解除対象のGameObjectです。
 */
void ClearPlayerState(GameObject& _object);

/**
 * @brief GameObjectがPlayer状態を持つか確認します。
 * @details PlayerStateComponentが存在し、かつ有効フラグが立っているかを返します。
 * @param[in] _object 確認対象のGameObjectです。
 * @return Player状態を持つ場合はtrueです。
 */
bool HasPlayerState(const GameObject& _object);

/**
 * @brief GameObjectのPlayer状態を取得します。
 * @details Componentが存在して有効なら内部状態へのポインタを返し、それ以外はnullptrを返します。
 * @param[in,out] _object 取得対象のGameObjectです。
 * @return Player以外の場合はnullptrを返します。
 */
PlayerState* GetPlayerState(GameObject& _object);

/**
 * @brief GameObjectのPlayer状態を取得します。
 * @details Componentが存在して有効なら内部状態へのポインタを返し、それ以外はnullptrを返します。
 * @param[in] _object 取得対象のGameObjectです。
 * @return Player以外の場合はnullptrを返します。
 */
const PlayerState* GetPlayerState(const GameObject& _object);

/**
 * @brief GameObjectのPlayer移動状態を取得します。
 * @details GameObjectが保持するKinematicMotionStateを参照で返します。
 * @param[in,out] _object 取得対象のGameObjectです。
 * @return Player以外でも対象GameObject固有の初期状態への参照を返します。
 */
PlayerMotionState& GetPlayerMotionState(GameObject& _object);

/**
 * @brief GameObjectのPlayer移動状態を取得します。
 * @details GameObjectが保持するKinematicMotionStateを参照で返します。
 * @param[in] _object 取得対象のGameObjectです。
 * @return Player以外では初期状態への参照を返します。
 */
const PlayerMotionState& GetPlayerMotionState(const GameObject& _object);
