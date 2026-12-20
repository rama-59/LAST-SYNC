#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

/**
 * @brief 接続時に使用する表示名の検証規約です。
 */
namespace UserNamePolicy
{
    inline constexpr std::size_t MAX_REQUEST_BYTES = 48;
    inline constexpr std::size_t MAX_ASSIGNED_BYTES = 80;

    /**
     * @brief 要求表示名の先頭と末尾にあるASCII空白を除去します。
     * @details 先頭と末尾を走査して空白・タブ・改行などを除き、残った範囲の文字列を返します。
     * @param[in] _userName 正規化する表示名です。
     * @return ASCII空白を除去した表示名です。
     */
    inline std::string NormalizeRequestedName(std::string _userName)
    {
        const auto isAsciiWhitespace = [](unsigned char _character)
        {
            return _character == ' '
                || (_character >= '\t' && _character <= '\r');
        };

        // 名前の先頭にあるASCII空白だけを読み飛ばし、文字本体の開始位置を求めます。
        std::size_t first = 0;
        while (first < _userName.size()
            && isAsciiWhitespace(static_cast<unsigned char>(_userName[first])))
        {
            ++first;
        }

        // 末尾も同様に狭めます。先頭位置を越えないため、空白だけの入力は空文字列になります。
        std::size_t last = _userName.size();
        while (last > first
            && isAsciiWhitespace(static_cast<unsigned char>(_userName[last - 1])))
        {
            --last;
        }

        return _userName.substr(first, last - first);
    }

    /**
     * @brief UTF-8文字列に制御文字が含まれないか確認します。
     * @details 先頭バイトと継続バイトから文字を復元し、空文字・不正符号化・制御文字・範囲外の符号位置を拒否します。
     * @param[in] _userName 検証するUTF-8文字列です。
     * @return 有効なUTF-8で、空文字と制御文字を含まない場合はtrueを返します。
     */
    inline bool IsValidUtf8Name(std::string_view _userName)
    {
        if (_userName.empty())
        {
            return false;
        }

        for (std::size_t index = 0; index < _userName.size();)
        {
            const unsigned char first = static_cast<unsigned char>(_userName[index]);
            std::uint32_t codePoint = 0;
            std::size_t length = 0;

            // 先頭バイトから1文字の長さと符号位置の上位部分を決め、不正な先頭バイトを拒否します。
            if (first <= 0x7F)
            {
                codePoint = first;
                length = 1;
            }
            else if (first >= 0xC2 && first <= 0xDF)
            {
                codePoint = first & 0x1F;
                length = 2;
            }
            else if (first >= 0xE0 && first <= 0xEF)
            {
                codePoint = first & 0x0F;
                length = 3;
            }
            else if (first >= 0xF0 && first <= 0xF4)
            {
                codePoint = first & 0x07;
                length = 4;
            }
            else
            {
                return false;
            }

            // 文字の途中で終わる入力を拒否してから、継続バイトを順番に検証します。
            if (index + length > _userName.size())
            {
                return false;
            }

            // 各継続バイトが10xxxxxx形式か確認し、下位6ビットをつなげて符号位置を復元します。
            for (std::size_t continuationIndex = 1; continuationIndex < length; ++continuationIndex)
            {
                const unsigned char continuation = static_cast<unsigned char>(
                    _userName[index + continuationIndex]);
                if ((continuation & 0xC0) != 0x80)
                {
                    return false;
                }
                codePoint = (codePoint << 6) | (continuation & 0x3F);
            }

            // 過長な符号化・サロゲート・Unicode範囲外と、表示名に使わない制御文字を除外します。
            if ((length == 3 && codePoint < 0x800)
                || (length == 4 && codePoint < 0x10000)
                || (codePoint >= 0xD800 && codePoint <= 0xDFFF)
                || codePoint > 0x10FFFF
                || codePoint <= 0x1F
                || (codePoint >= 0x7F && codePoint <= 0x9F))
            {
                return false;
            }

            index += length;
        }

        return true;
    }

    /**
     * @brief クライアントが要求する表示名を検証します。
     * @details 要求名のバイト数上限を確認し、UTF-8と制御文字の共通検証を通った場合だけtrueを返します。
     * @param[in] _userName 検証する要求表示名です。
     * @return 要求サイズとUTF-8規約を満たす場合はtrueを返します。
     */
    inline bool ValidateRequestedName(const std::string& _userName)
    {
        return _userName.size() <= MAX_REQUEST_BYTES
            && IsValidUtf8Name(_userName);
    }

    /**
     * @brief サーバーが割り当てる表示名を検証します。
     * @details 割当名用のバイト数上限を確認し、UTF-8と制御文字の共通検証を通った場合だけtrueを返します。
     * @param[in] _userName 検証する割当表示名です。
     * @return 割当サイズとUTF-8規約を満たす場合はtrueを返します。
     */
    inline bool ValidateAssignedName(const std::string& _userName)
    {
        return _userName.size() <= MAX_ASSIGNED_BYTES
            && IsValidUtf8Name(_userName);
    }
}
