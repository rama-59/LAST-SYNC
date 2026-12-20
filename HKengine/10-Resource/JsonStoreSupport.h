#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

/** @brief 小規模な設定Storeで共有するJSON解析と原子的保存を提供します。 */
namespace JsonStoreSupport
{
    /** @brief JSONの値です。 */
    struct Value
    {
        enum class TYPE
        {
            NULL_VALUE,
            BOOL,
            NUMBER,
            STRING,
            ARRAY,
            OBJECT,
        };
        TYPE m_type = TYPE::NULL_VALUE;
        bool m_boolean = false;
        double m_number = 0.0;
        std::string m_string;
        std::vector<Value> m_array;
        std::map<std::string, Value> m_object;
    };

    /** @brief JSON文字列をエスケープします。 @param[in] _value 対象文字列です。 @return JSON文字列の内容です。 */
    std::string Escape(const std::string& _value);
    /** @brief JSONテキストを解析します。 @param[in] _text 入力JSONです。 @param[out] _result 解析値です。 @return 完全で有限深さのJSONならtrueです。 */
    bool Parse(const std::string& _text, Value& _result);
    /** @brief オブジェクトの文字列プロパティを取得します。 */
    const std::string* String(const Value& _object, const char* _key);
    /** @brief オブジェクトのboolプロパティを取得します。 */
    const bool* Bool(const Value& _object, const char* _key);
    /** @brief オブジェクトの有限な数値プロパティを取得します。 */
    bool Number(const Value& _object, const char* _key, float& _result);
    /** @brief 三要素数値配列を取得します。 */
    bool Vector3(const Value& _object, const char* _key, float& _x, float& _y, float& _z);
    /** @brief 原子的に文字列を保存します。 @param[in] _path 保存先です。 @param[in] _contents 保存内容です。 @return 既存ファイルを置換できた場合はtrueです。 */
    bool WriteAtomically(const std::filesystem::path& _path, const std::string& _contents);
}
