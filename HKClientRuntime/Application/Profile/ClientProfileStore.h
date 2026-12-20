#pragma once

#include "01-Core/UserId.h"

#include <filesystem>
#include <string>

/**
 * @brief クライアント固有の識別子と表示名を単一プロセスで保持します。
 */
class ClientProfileStore
{
public:
    /**
     * @brief プロファイルストアを初期化します。
     * @details メンバーの既定値により、ロック未取得・未準備の状態で作成します。
     */
    ClientProfileStore() = default;

    /**
     * @brief 保持している排他ロックを解放します。
     * @details CloseLockを呼び、プロファイル用ロックファイルのハンドルを閉じます。
     */
    ~ClientProfileStore();

    /**
     * @brief プロファイルストアのコピー構築を禁止します。
     * @details 排他ロックの所有権が複数のインスタンスへ複製されるのを防ぎます。
     */
    ClientProfileStore(const ClientProfileStore&) = delete;
    /**
     * @brief プロファイルストアのコピー代入を禁止します。
     * @details 保持中の排他ロックがコピーで上書きされるのを防ぎます。
     */
    ClientProfileStore& operator=(const ClientProfileStore&) = delete;
    /**
     * @brief プロファイルストアのムーブ構築を禁止します。
     * @details 排他ロックと利用状態が別のインスタンスへ移されるのを防ぎます。
     */
    ClientProfileStore(ClientProfileStore&&) = delete;
    /**
     * @brief プロファイルストアのムーブ代入を禁止します。
     * @details 保持中の排他ロックと利用状態がムーブで置き換わるのを防ぎます。
     */
    ClientProfileStore& operator=(ClientProfileStore&&) = delete;

    /**
     * @brief 指定したプロファイルを排他で開きます。
     * @details ロック取得後に既存データを復元または新規保存し、ロック競合時は起動元に失敗を返します。
     * @param[in] _filePath プロファイルファイルへのData相対または絶対パスです。
     * @return 所有者として利用可能になった場合はtrueを返します。
     */
    bool Open(const std::filesystem::path& _filePath);

    /**
     * @brief プロファイルを利用可能な状態で開けたか確認します。
     * @details Openが正常完了したことを示すm_isReadyを返します。
     * @return 利用可能な場合はtrueを返します。
     */
    bool IsReady() const;

    /**
     * @brief 現在のユーザー識別子を取得します。
     * @details 保持中のm_userIdを読み取り専用の参照で返します。
     * @return 現在のユーザー識別子への参照を返します。
     */
    const UserId& GetUserId() const;

    /**
     * @brief 現在のプレイヤー表示名を取得します。
     * @details 保持中のm_playerNameを読み取り専用の参照で返します。
     * @return 現在のUTF-8表示名への参照を返します。
     */
    const std::string& GetPlayerName() const;

    /**
     * @brief 表示名を正規化して保存します。
     * @details 名前を正規化・検証し、保存に成功した場合に保持中の名前を更新します。
     * @param[in] _playerName 保存するUTF-8表示名です。
     * @return 検証と保存に成功した場合はtrueを返します。
     */
    bool SavePlayerName(const std::string& _playerName);

    /**
     * @brief 直近の失敗理由を取得します。
     * @details 保持中のm_errorを読み取り専用の参照で返します。
     * @return エラー文字列への参照を返します。
     */
    const std::string& GetError() const;

private:
    /**
     * @brief 保持中の排他ロックを解放します。
     * @details ロックハンドルがあればCloseHandleで閉じ、保持値をnullptrに戻します。
     */
    void CloseLock();

    /**
     * @brief プロファイル内容をファイルから厳密に読み込みます。
     * @details 全3行の形式・バージョン・キーを確認し、UUIDと正規化済み表示名を検証して取り出します。
     * @param[in] _filePath 読み込むプロファイルファイルです。
     * @param[out] _userId 読み込んだ識別子の出力先です。
     * @param[out] _playerName 読み込んだ表示名の出力先です。
     * @return 読み込みと検証に成功した場合はtrueを返します。
     */
    bool LoadProfile(
        const std::filesystem::path& _filePath,
        UserId& _userId,
        std::string& _playerName);

    /**
     * @brief 現在のプロファイル内容を一時ファイル経由で保存します。
     * @details 検証済みIDと表示名を一意な一時ファイルへ書き出してフラッシュし、成功時に保存先を置き換えます。
     * @param[in] _userId 保存する識別子です。
     * @param[in] _playerName 保存する表示名です。
     * @return 既存ファイルを保護したまま保存に成功した場合はtrueを返します。
     */
    bool SaveProfile(const UserId& _userId, const std::string& _playerName);

    std::filesystem::path m_filePath;
    void* m_lockHandle = nullptr;
    UserId m_userId{};
    std::string m_playerName;
    std::string m_error;
    bool m_isReady = false;
};
