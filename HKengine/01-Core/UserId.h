#pragma once

#include <array>
#include <cstdint>
#include <string>

/**
 * @brief ユーザーを永続的に識別するUUIDです。
 */
struct UserId
{
    std::array<std::uint8_t, 16> m_bytes{};

    /**
     * @brief ユーザー識別子が一致するか比較します。
     * @details 16バイトのBytes配列を比較し、全要素が一致した場合にtrueを返します。
     */
    bool operator==(const UserId&) const = default;
};

/**
 * @brief UserIdの生成と文字列表現を扱います。
 */
namespace UserIdUtility
{
    /**
     * @brief OSが生成したUUIDを取得します。
     * @details CoCreateGuidでGUIDを生成し、各フィールドをUUID文字列と対応する順序の16バイトに格納します。
     * @return 生成に失敗した場合は無効なUserIdを返します。
     */
    UserId Create();

    /**
     * @brief UserIdがnil UUIDではないか確認します。
     * @details 16バイトを走査し、0以外のバイトが1つでもあれば有効と判定します。
     * @param[in] _userId 確認するUserIdです。
     * @return 有効なUUIDの場合はtrueを返します。
     */
    bool IsValid(const UserId& _userId);

    /**
     * @brief UserIdを標準UUID文字列へ変換します。
     * @details 各バイトを小文字の16進数2桁へ変換し、所定の4か所にハイフンを挿入します。
     * @param[in] _userId 変換するUserIdです。
     * @return 小文字ハイフン区切りUUID文字列を返します。
     */
    std::string ToString(const UserId& _userId);

    /**
     * @brief 標準UUID文字列をUserIdへ変換します。
     * @details 36文字とハイフン位置を確認して16進数を復号し、非nil UUIDの場合だけ出力先を更新します。
     * @param[in] _text 変換するUUID文字列です。
     * @param[out] _userId 成功時に変換結果を格納します。
     * @return 正しい非nil UUIDの場合はtrueを返します。
     */
    bool Parse(const std::string& _text, UserId& _userId);
}
