#pragma once

#include "LobbyClient.h"
#include <filesystem>

/** @brief プロフィールごとに、参加済み試合の閲覧資格だけを保存します。 */
class ReplayHistory
{
public:
    struct Entry
    {
        std::string lobbyUrl, matchId;
        std::string mapName;
        UserId viewIdentity{};
        std::uint32_t clientId = 0;
        std::uint64_t unixSeconds = 0;

        /** @brief リプレイ取得要求の本文を作成します。 @return 試合IDと閲覧専用資格を含む内部用文字列です。 */
        std::string RequestPayload() const;
    };

    /** @brief 保存済み履歴を読み込みます。ゲストではメモリ内だけに保持します。
     * @param[in] userId プロフィールの永続IDです。
     * @param[in] isPersistent プロフィールの排他所有者ならtrueです。
     * @param[in] directory 保存先の親フォルダーです。空ならDataの既定フォルダーです。
     * @return 読み込みに成功した場合はtrueです。 */
    bool Configure(const UserId& userId, bool isPersistent, const std::filesystem::path& directory = {});

    /** @brief 戦闘参加が成功した試合を履歴へ保存します。
     * @param[in] lobbyUrl 利用したロビーのURLです。
     * @param[in] assignment 参加券を含む割り当て情報です。
     * @param[in] clientId HandshakeAckで取得した本人のClientIDです。
     * @return 保存に成功した場合はtrueです。 */
    bool Remember(const std::string& lobbyUrl, const LobbyClient::State& assignment, std::uint32_t clientId,
        const std::string& mapName = {});

    /** @brief 新しい順の参加履歴を参照します。 @return UIスレッドが所有する履歴です。 */
    const std::vector<Entry>& GetEntries() const { return m_entries; }
    /** @brief 直近の履歴保存・読込エラーを取得します。 @return 表示用の説明です。 */
    const std::string& GetError() const { return m_error; }

private:
    /** @brief 履歴を一時ファイルに書き、成功時だけ置き換えます。 @return 成功ならtrueです。 */
    bool Save();
    std::vector<Entry> m_entries;
    std::filesystem::path m_path;
    std::string m_error;
    bool m_isConfigured = false;
};
