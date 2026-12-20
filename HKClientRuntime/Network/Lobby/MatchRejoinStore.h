#pragma once

#include "LobbyClient.h"
#include "01-Core/ClientId.h"
#include <filesystem>

/** @brief 通常プロフィールで入場が確定した直近の試合の参加券を保持します。 */
class MatchRejoinStore final
{
public:
    /** @brief プロフィールと接続経路が一致する参加券を復元します。 */
    void Configure(const UserId& _owner, const std::string& _lobbyUrl, const std::string& _lanHost);
    /** @brief 入場した本人の接続情報だけを保存します。 @return ディスクにも保存できた場合はtrueです。 */
    bool Remember(const LobbyClient::State& _assignment, ClientId _clientId, const std::string& _name,
                  std::uint64_t _mapFingerprint, std::uint64_t _streamId);
    /** @brief 退出・試合終了でメモリとファイルの参加券を破棄します。 */
    void Forget();
    /** @brief 有効期間内の参加券があるかを返します。 */
    bool CanRejoin() const;
    /** @brief 復帰時に使用する割り当てを返します。 */
    const LobbyClient::State& GetAssignment() const { return m_assignment; }
    /** @brief 復帰先で照合する元のプレイヤーIDを返します。 */
    ClientId GetClientId() const { return m_clientId; }
    /** @brief 旧接続と同じ差分履歴を使い回さないためのストリームIDを返します。 */
    std::uint64_t GetStreamId() const { return m_streamId; }

private:
    std::filesystem::path m_path;
    std::string m_context;
    LobbyClient::State m_assignment;
    ClientId m_clientId = INVALID_CLIENT_ID;
    std::uint64_t m_streamId = 0;
    std::int64_t m_expiresAt = 0;
};
