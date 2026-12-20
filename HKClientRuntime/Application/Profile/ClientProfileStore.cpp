#include "ClientProfileStore.h"

#include "08-Platform/DataPathResolver.h"
#include "12-Network/UserName.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>

namespace
{
    constexpr char PROFILE_SIGNATURE[] = "HKCLIENT_PROFILE";
    constexpr unsigned int PROFILE_VERSION = 1;
    constexpr char DEFAULT_PLAYER_NAME[] = "Player";

    /**
     * @brief Win32エラー番号を利用者向け文字列へ変換します。
     * @details 操作名に失敗メッセージと10進数のエラー番号を連結します。
     * @param[in] _errorCode 変換するWin32エラー番号です。
     * @return エラー番号を含む文字列を返します。
     */
    std::string MakeWin32Error(const char* _operation, DWORD _errorCode)
    {
        return std::string(_operation) + " failed (Win32 error "
            + std::to_string(_errorCode) + ")";
    }

    /**
     * @brief 行の残りが空白だけか確認します。
     * @details 残りの空白を読み飛ばし、入力末尾に達したかを判定します。
     * @param[in] _input 確認する入力ストリームです。
     * @return 空白だけの場合はtrueを返します。
     */
    bool HasOnlyTrailingWhitespace(std::istringstream& _input)
    {
        _input >> std::ws;
        return _input.eof();
    }

    /**
     * @brief プロファイルの1行をキーと引用文字列として読み取ります。
     * @details キーと引用符付きの値を取り出し、末尾に空白以外の文字がないことを確認します。
     * @param[in] _line 読み取る行です。
     * @param[out] _key 読み取ったキーの出力先です。
     * @param[out] _value 読み取った値の出力先です。
     * @return 行が厳密なキーと引用文字列の場合はtrueを返します。
     */
    bool ParseQuotedLine(
        const std::string& _line,
        std::string& _key,
        std::string& _value)
    {
        std::istringstream input(_line);
        if (!(input >> _key))
        {
            return false;
        }
        input >> std::ws;
        if (input.peek() != '"')
        {
            return false;
        }
        if (!(input >> std::quoted(_value)))
        {
            return false;
        }
        return HasOnlyTrailingWhitespace(input);
    }

    /**
     * @brief 保持するプロファイル値が保存規約を満たすか確認します。
     * @details UUIDが非nilで、名前が正規化済みかつ表示名の検証規約を満たすことを確認します。
     * @param[in] _userId 確認するユーザー識別子です。
     * @param[in] _playerName 確認する表示名です。
     * @return 保存可能な場合はtrueを返します。
     */
    bool IsValidProfile(const UserId& _userId, const std::string& _playerName)
    {
        return UserIdUtility::IsValid(_userId)
            && _playerName == UserNamePolicy::NormalizeRequestedName(_playerName)
            && UserNamePolicy::ValidateRequestedName(_playerName);
    }

    /**
     * @brief プロファイルの保存内容をテキストへ変換します。
     * @details 識別文字列とバージョン、引用符付きのUUIDと表示名を3行の文字列に組み立てます。
     * @param[in] _userId 保存するユーザー識別子です。
     * @param[in] _playerName 保存する表示名です。
     * @return プロファイル形式のUTF-8テキストを返します。
     */
    std::string BuildProfileText(const UserId& _userId, const std::string& _playerName)
    {
        std::ostringstream output;
        output << PROFILE_SIGNATURE << " " << PROFILE_VERSION << '\n'
            << "user_id " << std::quoted(UserIdUtility::ToString(_userId)) << '\n'
            << "user_name " << std::quoted(_playerName) << '\n';
        return output.str();
    }
}

/**
 * @brief 保持している排他ロックを解放します。
 * @details CloseLockを呼び、プロファイル用ロックファイルのハンドルを閉じます。
 */
ClientProfileStore::~ClientProfileStore()
{
    CloseLock();
}

/**
 * @brief 指定したプロファイルを排他で開きます。
 * @details ロック取得後に既存データを復元または新規保存し、ロック競合時は起動元に失敗を返します。
 * @param[in] _filePath プロファイルファイルへのData相対または絶対パスです。
 * @return 所有者として利用可能になった場合はtrueを返します。
 */
bool ClientProfileStore::Open(const std::filesystem::path& _filePath)
{
    if (m_isReady)
    {
        m_error = "Client profile store is already open.";
        return false;
    }

    m_error.clear();
    m_filePath = DataPathResolver::Resolve(_filePath);
    if (m_filePath.empty())
    {
        m_error = "Client profile path is empty.";
        return false;
    }

    std::error_code errorCode;
    if (m_filePath.has_parent_path())
    {
        std::filesystem::create_directories(m_filePath.parent_path(), errorCode);
        if (errorCode)
        {
            m_error = "Could not create client profile directory: " + errorCode.message();
            return false;
        }
    }

    // 同じプロファイルの同時使用を防ぐため、別のロックファイルを共有不可で開いて保持します。
    const std::filesystem::path lockPath = m_filePath.native() + L".lock";
    HANDLE lockHandle = CreateFileW(
        lockPath.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (lockHandle == INVALID_HANDLE_VALUE)
    {
        const DWORD lockError = GetLastError();
        m_error = MakeWin32Error("Could not acquire client profile lock", lockError);
        return false;
    }
    m_lockHandle = lockHandle;

    // 保存済みなら同じIDと名前を復元し、未作成なら新しいIDを発行して初回保存します。
    if (std::filesystem::exists(m_filePath, errorCode))
    {
        if (errorCode)
        {
            m_error = "Could not inspect client profile: " + errorCode.message();
            CloseLock();
            return false;
        }

        UserId restoredUserId;
        std::string restoredPlayerName;
        if (!LoadProfile(m_filePath, restoredUserId, restoredPlayerName))
        {
            CloseLock();
            return false;
        }
        m_userId = restoredUserId;
        m_playerName = std::move(restoredPlayerName);
    }
    else
    {
        if (errorCode)
        {
            m_error = "Could not inspect client profile: " + errorCode.message();
            CloseLock();
            return false;
        }

        m_userId = UserIdUtility::Create();
        if (!UserIdUtility::IsValid(m_userId))
        {
            m_error = "Could not generate client profile user ID.";
            CloseLock();
            return false;
        }
        m_playerName = DEFAULT_PLAYER_NAME;
        if (!SaveProfile(m_userId, m_playerName))
        {
            CloseLock();
            return false;
        }
    }

    // 読み込みまたは初回保存が成功したため、ロックを保持する通常ユーザーとして利用可能にします。
    m_isReady = true;
    return true;
}

/**
 * @brief プロファイルを利用可能な状態で開けたか確認します。
 * @details Openが正常完了したことを示すm_isReadyを返します。
 * @return 利用可能な場合はtrueを返します。
 */
bool ClientProfileStore::IsReady() const
{
    return m_isReady;
}

/**
 * @brief 現在のユーザー識別子を取得します。
 * @details 保持中のm_userIdを読み取り専用の参照で返します。
 * @return 現在のユーザー識別子への参照を返します。
 */
const UserId& ClientProfileStore::GetUserId() const
{
    return m_userId;
}

/**
 * @brief 現在のプレイヤー表示名を取得します。
 * @details 保持中のm_playerNameを読み取り専用の参照で返します。
 * @return 現在のUTF-8表示名への参照を返します。
 */
const std::string& ClientProfileStore::GetPlayerName() const
{
    return m_playerName;
}

/**
 * @brief 表示名を正規化して保存します。
 * @details 名前を正規化・検証し、保存に成功した場合に保持中の名前を更新します。
 * @param[in] _playerName 保存するUTF-8表示名です。
 * @return 検証と保存に成功した場合はtrueを返します。
 */
bool ClientProfileStore::SavePlayerName(const std::string& _playerName)
{
    if (!m_isReady)
    {
        m_error = "Client profile store is not open.";
        return false;
    }

    // 名前を共通ルールで正規化し、通信にも使えるUTF-8と長さの条件を確認します。
    const std::string normalizedName = UserNamePolicy::NormalizeRequestedName(_playerName);
    if (!UserNamePolicy::ValidateRequestedName(normalizedName))
    {
        m_error = "Player name must be valid UTF-8 and at most 48 bytes.";
        return false;
    }

    if (!SaveProfile(m_userId, normalizedName))
    {
        return false;
    }

    m_playerName = normalizedName;
    m_error.clear();
    return true;
}

/**
 * @brief 直近の失敗理由を取得します。
 * @details 保持中のm_errorを読み取り専用の参照で返します。
 * @return エラー文字列への参照を返します。
 */
const std::string& ClientProfileStore::GetError() const
{
    return m_error;
}

/**
 * @brief 保持中の排他ロックを解放します。
 * @details ロックハンドルがあればCloseHandleで閉じ、保持値をnullptrに戻します。
 */
void ClientProfileStore::CloseLock()
{
    if (m_lockHandle != nullptr)
    {
        CloseHandle(static_cast<HANDLE>(m_lockHandle));
        m_lockHandle = nullptr;
    }
}

/**
 * @brief プロファイル内容をファイルから厳密に読み込みます。
 * @details 全3行の形式・バージョン・キーを確認し、UUIDと正規化済み表示名を検証して取り出します。
 * @param[in] _filePath 読み込むプロファイルファイルです。
 * @param[out] _userId 読み込んだ識別子の出力先です。
 * @param[out] _playerName 読み込んだ表示名の出力先です。
 * @return 読み込みと検証に成功した場合はtrueを返します。
 */
bool ClientProfileStore::LoadProfile(
    const std::filesystem::path& _filePath,
    UserId& _userId,
    std::string& _playerName)
{
    std::ifstream input(_filePath, std::ios::binary);
    if (!input)
    {
        m_error = "Could not open client profile for reading.";
        return false;
    }

    // 識別行・UUID行・名前行の3行だけを受け入れ、欠損と余分な行を検出します。
    std::string signatureLine;
    std::string userIdLine;
    std::string playerNameLine;
    std::string extraLine;
    bool hasExactLineCount = static_cast<bool>(std::getline(input, signatureLine));
    if (hasExactLineCount)
    {
        hasExactLineCount = static_cast<bool>(std::getline(input, userIdLine));
    }
    if (hasExactLineCount)
    {
        hasExactLineCount = static_cast<bool>(std::getline(input, playerNameLine));
    }
    if (hasExactLineCount)
    {
        hasExactLineCount = !std::getline(input, extraLine);
    }
    if (hasExactLineCount)
    {
        hasExactLineCount = !input.bad();
    }
    if (!hasExactLineCount)
    {
        m_error = "Client profile must contain exactly three lines.";
        return false;
    }

    // バイナリ読み込みで残るCRを取り除き、LFとCRLFのどちらでも同じ内容として検証します。
    if (!signatureLine.empty() && signatureLine.back() == '\r')
    {
        signatureLine.pop_back();
    }
    if (!userIdLine.empty() && userIdLine.back() == '\r')
    {
        userIdLine.pop_back();
    }
    if (!playerNameLine.empty() && playerNameLine.back() == '\r')
    {
        playerNameLine.pop_back();
    }

    if (signatureLine != std::string(PROFILE_SIGNATURE) + " " + std::to_string(PROFILE_VERSION))
    {
        m_error = "Client profile has an unsupported signature or version.";
        return false;
    }

    // 引用文字列とキー名を確認し、UUIDと保存時の名前規約まで検証します。
    std::string userIdKey;
    std::string userIdText;
    std::string playerNameKey;
    bool isProfileValid = ParseQuotedLine(userIdLine, userIdKey, userIdText);
    if (isProfileValid)
    {
        isProfileValid = ParseQuotedLine(playerNameLine, playerNameKey, _playerName);
    }
    if (isProfileValid)
    {
        isProfileValid = userIdKey == "user_id" && playerNameKey == "user_name";
    }
    if (isProfileValid)
    {
        isProfileValid = UserIdUtility::Parse(userIdText, _userId);
    }
    if (isProfileValid)
    {
        isProfileValid = IsValidProfile(_userId, _playerName);
    }
    if (!isProfileValid)
    {
        m_error = "Client profile contains an invalid user ID or player name.";
        return false;
    }

    return true;
}

/**
 * @brief 現在のプロファイル内容を一時ファイル経由で保存します。
 * @details 検証済みIDと表示名を一意な一時ファイルへ書き出してフラッシュし、成功時に保存先を置き換えます。
 * @param[in] _userId 保存する識別子です。
 * @param[in] _playerName 保存する表示名です。
 * @return 既存ファイルを保護したまま保存に成功した場合はtrueを返します。
 */
bool ClientProfileStore::SaveProfile(const UserId& _userId, const std::string& _playerName)
{
    if (!IsValidProfile(_userId, _playerName))
    {
        m_error = "Client profile values are invalid.";
        return false;
    }

    // 既存ファイルを直接書き換えず、一意な名前の一時ファイルへ新しい内容を保存します。
    const UserId temporaryId = UserIdUtility::Create();
    if (!UserIdUtility::IsValid(temporaryId))
    {
        m_error = "Could not generate client profile temporary file ID.";
        return false;
    }
    const std::filesystem::path temporaryPath = m_filePath.native() + L"."
        + std::filesystem::path(UserIdUtility::ToString(temporaryId)).native() + L".tmp";
    HANDLE temporaryHandle = CreateFileW(
        temporaryPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (temporaryHandle == INVALID_HANDLE_VALUE)
    {
        m_error = MakeWin32Error("Could not create client profile temporary file", GetLastError());
        return false;
    }

    // 書き込みの成否と実際のバイト数を確認し、内容をフラッシュしてからハンドルを閉じます。
    const std::string content = BuildProfileText(_userId, _playerName);
    DWORD bytesWritten = 0;
    const BOOL writeResult = WriteFile(
        temporaryHandle,
        content.data(),
        static_cast<DWORD>(content.size()),
        &bytesWritten,
        nullptr);
    DWORD writeSystemError = ERROR_SUCCESS;
    if (writeResult == FALSE)
    {
        // 後続のAPI呼び出しで失われないよう、書き込み直後のエラーを保存します。
        writeSystemError = GetLastError();
    }
    DWORD writeError = ERROR_SUCCESS;
    if (writeResult == FALSE)
    {
        writeError = writeSystemError;
        if (writeSystemError == ERROR_SUCCESS)
        {
            writeError = ERROR_WRITE_FAULT;
        }
    }
    else if (bytesWritten != content.size())
    {
        writeError = ERROR_WRITE_FAULT;
    }
    else if (FlushFileBuffers(temporaryHandle) == FALSE)
    {
        const DWORD flushError = GetLastError();
        writeError = flushError;
        if (flushError == ERROR_SUCCESS)
        {
            writeError = ERROR_WRITE_FAULT;
        }
    }
    CloseHandle(temporaryHandle);

    // 一時ファイルの書き込みに失敗した場合はそれを削除し、既存プロファイルを維持します。
    if (writeError != ERROR_SUCCESS)
    {
        std::error_code errorCode;
        std::filesystem::remove(temporaryPath, errorCode);
        m_error = MakeWin32Error("Could not write client profile temporary file", writeError);
        return false;
    }

    // 書き込みを完了した一時ファイルで保存先を置き換え、失敗時は残った一時ファイルを片付けます。
    const BOOL didReplace = MoveFileExW(
        temporaryPath.c_str(),
        m_filePath.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (didReplace == FALSE)
    {
        const DWORD replaceError = GetLastError();
        std::error_code errorCode;
        std::filesystem::remove(temporaryPath, errorCode);
        m_error = MakeWin32Error("Could not replace client profile", replaceError);
        return false;
    }

    return true;
}
