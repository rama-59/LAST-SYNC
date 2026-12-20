#include "UserId.h"

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#else
#include <sys/random.h>
#include <cerrno>
#endif

#include <array>

#ifdef _WIN32
#pragma comment(lib, "ole32.lib")
#endif

namespace
{
    constexpr char HEX_DIGITS[] = "0123456789abcdef";

    /**
     * @brief 16進数文字を数値へ変換します。
     * @details 数字と大小英字のA～Fを0～15へ変換し、それ以外は-1にします。
     * @param[in] _character 変換する文字です。
     * @return 16進数でない場合は-1を返します。
     */
    int GetHexValue(char _character)
    {
        if (_character >= '0' && _character <= '9')
        {
            return _character - '0';
        }
        if (_character >= 'a' && _character <= 'f')
        {
            return _character - 'a' + 10;
        }
        if (_character >= 'A' && _character <= 'F')
        {
            return _character - 'A' + 10;
        }
        return -1;
    }
}

/**
 * @brief OSが生成したUUIDをUserIdへ変換します。
 * @details CoCreateGuidでGUIDを生成し、各フィールドをUUID文字列と対応する順序の16バイトに格納します。
 * @return 生成に失敗した場合は無効なUserIdを返します。
 */
UserId UserIdUtility::Create()
{
#ifdef _WIN32
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid)))
    {
        return {};
    }

    // GUIDの整数フィールドを上位バイトから展開し、UUID文字列表記と対応する16バイトに揃えます。
    UserId userId;
    userId.m_bytes[0] = static_cast<std::uint8_t>(guid.Data1 >> 24);
    userId.m_bytes[1] = static_cast<std::uint8_t>(guid.Data1 >> 16);
    userId.m_bytes[2] = static_cast<std::uint8_t>(guid.Data1 >> 8);
    userId.m_bytes[3] = static_cast<std::uint8_t>(guid.Data1);
    userId.m_bytes[4] = static_cast<std::uint8_t>(guid.Data2 >> 8);
    userId.m_bytes[5] = static_cast<std::uint8_t>(guid.Data2);
    userId.m_bytes[6] = static_cast<std::uint8_t>(guid.Data3 >> 8);
    userId.m_bytes[7] = static_cast<std::uint8_t>(guid.Data3);
    for (std::size_t index = 0; index < 8; ++index)
    {
        userId.m_bytes[8 + index] = guid.Data4[index];
    }
    return userId;
#else
    UserId userId;
    std::size_t offset = 0;
    while (offset < userId.m_bytes.size())
    {
        const ssize_t count = getrandom(userId.m_bytes.data() + offset, userId.m_bytes.size() - offset, 0);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            return {};
        }
        offset += static_cast<std::size_t>(count);
    }
    // UUID v4 / RFC variant。ネットワーク上の16バイト表現は既存形式と同じです。
    userId.m_bytes[6] = (userId.m_bytes[6] & 0x0f) | 0x40;
    userId.m_bytes[8] = (userId.m_bytes[8] & 0x3f) | 0x80;
    return userId;
#endif
}

/**
 * @brief UserIdがnil UUIDではないか確認します。
 * @details 16バイトを走査し、0以外のバイトが1つでもあれば有効と判定します。
 * @param[in] _userId 確認するUserIdです。
 * @return 有効なUUIDの場合はtrueを返します。
 */
bool UserIdUtility::IsValid(const UserId& _userId)
{
    for (const std::uint8_t byte : _userId.m_bytes)
    {
        if (byte != 0)
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief UserIdを標準UUID文字列へ変換します。
 * @details 各バイトを小文字の16進数2桁へ変換し、所定の4か所にハイフンを挿入します。
 * @param[in] _userId 変換するUserIdです。
 * @return 小文字ハイフン区切りUUID文字列を返します。
 */
std::string UserIdUtility::ToString(const UserId& _userId)
{
    std::string text;
    text.reserve(36);
    for (std::size_t index = 0; index < _userId.m_bytes.size(); ++index)
    {
        // UUIDの区切り位置だけハイフンを入れ、各バイトを上位・下位の16進数2桁へ分けます。
        if (index == 4 || index == 6 || index == 8 || index == 10)
        {
            text.push_back('-');
        }
        text.push_back(HEX_DIGITS[_userId.m_bytes[index] >> 4]);
        text.push_back(HEX_DIGITS[_userId.m_bytes[index] & 0x0F]);
    }
    return text;
}

/**
 * @brief 標準UUID文字列をUserIdへ変換します。
 * @details 36文字とハイフン位置を確認して16進数を復号し、非nil UUIDの場合だけ出力先を更新します。
 * @param[in] _text 変換するUUID文字列です。
 * @param[out] _userId 成功時に変換結果を格納します。
 * @return 正しい非nil UUIDの場合はtrueを返します。
 */
bool UserIdUtility::Parse(const std::string& _text, UserId& _userId)
{
    if (_text.size() != 36
        || _text[8] != '-'
        || _text[13] != '-'
        || _text[18] != '-'
        || _text[23] != '-')
    {
        return false;
    }

    // 区切りを読み飛ばしながら16進数2文字を1バイトへ戻し、不正文字があれば中断します。
    UserId restoredUserId;
    std::size_t textIndex = 0;
    for (std::size_t byteIndex = 0; byteIndex < restoredUserId.m_bytes.size(); ++byteIndex)
    {
        if (textIndex == 8 || textIndex == 13 || textIndex == 18 || textIndex == 23)
        {
            ++textIndex;
        }
        const int high = GetHexValue(_text[textIndex++]);
        const int low = GetHexValue(_text[textIndex++]);
        if (high < 0 || low < 0)
        {
            return false;
        }
        restoredUserId.m_bytes[byteIndex] = static_cast<std::uint8_t>((high << 4) | low);
    }

    // 全桁を復元できても全ゼロのUUIDは識別子として受理せず、出力値の更新を止めます。
    if (!IsValid(restoredUserId))
    {
        return false;
    }

    _userId = restoredUserId;
    return true;
}

