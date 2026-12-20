#include "EditorModelHistoryStore.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include "08-Platform/DataPathResolver.h"
#include "10-Resource/ResourcePaths.h"

namespace
{
    std::atomic_uint64_t g_temporaryFileCounter = 0;

    /** @brief 原子的な置換用の一時ファイル名を作成します。 @param[in] _targetPath 保存対象のパスです。 @return 対象と同じディレクトリに置く一時パスです。 */
    std::filesystem::path BuildTemporaryPath(const std::filesystem::path& _targetPath)
    {
        const unsigned long processId = GetCurrentProcessId();
        const uint64_t counter = ++g_temporaryFileCounter;
        return _targetPath.parent_path() / (_targetPath.filename().wstring()
            + L"." + std::to_wstring(processId) + L"." + std::to_wstring(counter) + L".tmp");
    }

    /** @brief UTF-8文字列をJSON文字列へ変換します。 @param[in] _value 変換する文字列です。 @return JSONで使えるエスケープ済み文字列です。 */
    std::string EscapeJsonString(const std::string& _value)
    {
        static constexpr char HEX[] = "0123456789ABCDEF";
        std::string escaped;
        escaped.reserve(_value.size());
        for (const unsigned char character : _value)
        {
            switch (character)
            {
            case '"':
                escaped += "\\\"";
                break;
            case '\\':
                escaped += "\\\\";
                break;
            case '\b':
                escaped += "\\b";
                break;
            case '\f':
                escaped += "\\f";
                break;
            case '\n':
                escaped += "\\n";
                break;
            case '\r':
                escaped += "\\r";
                break;
            case '\t':
                escaped += "\\t";
                break;
            default:
                if (character < 0x20)
                {
                    escaped += "\\u00";
                    escaped.push_back(HEX[character >> 4]);
                    escaped.push_back(HEX[character & 0x0F]);
                }
                else
                {
                    escaped.push_back(static_cast<char>(character));
                }
                break;
            }
        }
        return escaped;
    }

    /** @brief JSONを厳密に読み込む最小パーサーです。 */
    class JsonParser final
    {
    public:
        /** @brief JSONテキストを設定します。 @param[in] _json 読み込むJSONです。 */
        explicit JsonParser(const std::string& _json)
            : m_json(_json)
        {
        }

        /** @brief モデル履歴のJSONを解析します。 @param[out] _outEntries 読み込んだモデル履歴です。 @param[out] _outGameModelPath 読み込んだゲームモデルです。 @return スキーマを含めて正しい場合はtrueです。 */
        bool Parse(std::vector<EditorModelEntry>& _outEntries, std::string& _outGameModelPath)
        {
            if (m_json.size() >= 3
                && static_cast<unsigned char>(m_json[0]) == 0xEF
                && static_cast<unsigned char>(m_json[1]) == 0xBB
                && static_cast<unsigned char>(m_json[2]) == 0xBF)
            {
                m_index = 3;
            }
            SkipWhitespace();
            if (!Consume('{'))
            {
                return false;
            }

            bool hasModels = false;
            bool hasGameModel = false;
            SkipWhitespace();
            if (!Consume('}'))
            {
                while (true)
                {
                    std::string key;
                    if (!ParseString(key))
                    {
                        return false;
                    }
                    if (!Consume(':'))
                    {
                        return false;
                    }
                    if (key == "models" && !hasModels)
                    {
                        if (!ParseModels(_outEntries))
                        {
                            return false;
                        }
                        hasModels = true;
                    }
                    else if (key == "gameModel" && !hasGameModel)
                    {
                        if (!ParseString(_outGameModelPath))
                        {
                            return false;
                        }
                        hasGameModel = true;
                    }
                    else
                    {
                        // 未知のキーと重複キーは、この履歴形式では受け付けません。
                        return false;
                    }

                    SkipWhitespace();
                    if (Consume('}'))
                    {
                        break;
                    }
                    if (!Consume(','))
                    {
                        return false;
                    }
                }
            }
            SkipWhitespace();
            return hasModels && m_index == m_json.size();
        }

    private:
        /** @brief 空白を読み飛ばします。 */
        void SkipWhitespace()
        {
            while (m_index < m_json.size()
                && (m_json[m_index] == ' ' || m_json[m_index] == '\t'
                    || m_json[m_index] == '\n' || m_json[m_index] == '\r'))
            {
                ++m_index;
            }
        }

        /** @brief 期待する記号を消費します。 @param[in] _expected 期待する記号です。 @return 消費できた場合はtrueです。 */
        bool Consume(char _expected)
        {
            SkipWhitespace();
            if (m_index >= m_json.size() || m_json[m_index] != _expected)
            {
                return false;
            }
            ++m_index;
            return true;
        }

        /** @brief 16進文字を値へ変換します。 @param[in] _character 変換する文字です。 @param[out] _outValue 変換結果です。 @return 16進文字の場合はtrueです。 */
        static bool TryGetHexValue(char _character, uint32_t& _outValue)
        {
            if (_character >= '0' && _character <= '9')
            {
                _outValue = _character - '0';
            }
            else if (_character >= 'a' && _character <= 'f')
            {
                _outValue = _character - 'a' + 10;
            }
            else if (_character >= 'A' && _character <= 'F')
            {
                _outValue = _character - 'A' + 10;
            }
            else
            {
                return false;
            }
            return true;
        }

        /** @brief \uXXXXのコード単位を読み込みます。 @param[out] _outCodeUnit 読み込んだコード単位です。 @return 読み込めた場合はtrueです。 */
        bool ParseUnicodeCodeUnit(uint32_t& _outCodeUnit)
        {
            if (m_index + 4 > m_json.size())
            {
                return false;
            }
            _outCodeUnit = 0;
            for (int index = 0; index < 4; ++index)
            {
                uint32_t value = 0;
                if (!TryGetHexValue(m_json[m_index++], value))
                {
                    return false;
                }
                _outCodeUnit = (_outCodeUnit << 4) | value;
            }
            return true;
        }

        /** @brief UnicodeコードポイントをUTF-8として追記します。 @param[in] _codePoint 追記するコードポイントです。 @param[out] _outString 追記先です。 */
        static void AppendUtf8(uint32_t _codePoint, std::string& _outString)
        {
            if (_codePoint <= 0x7F)
            {
                _outString.push_back(static_cast<char>(_codePoint));
            }
            else if (_codePoint <= 0x7FF)
            {
                _outString.push_back(static_cast<char>(0xC0 | (_codePoint >> 6)));
                _outString.push_back(static_cast<char>(0x80 | (_codePoint & 0x3F)));
            }
            else if (_codePoint <= 0xFFFF)
            {
                _outString.push_back(static_cast<char>(0xE0 | (_codePoint >> 12)));
                _outString.push_back(static_cast<char>(0x80 | ((_codePoint >> 6) & 0x3F)));
                _outString.push_back(static_cast<char>(0x80 | (_codePoint & 0x3F)));
            }
            else
            {
                _outString.push_back(static_cast<char>(0xF0 | (_codePoint >> 18)));
                _outString.push_back(static_cast<char>(0x80 | ((_codePoint >> 12) & 0x3F)));
                _outString.push_back(static_cast<char>(0x80 | ((_codePoint >> 6) & 0x3F)));
                _outString.push_back(static_cast<char>(0x80 | (_codePoint & 0x3F)));
            }
        }

        /** @brief JSON文字列を読み込みます。 @param[out] _outString 読み込んだ文字列です。 @return 読み込めた場合はtrueです。 */
        bool ParseString(std::string& _outString)
        {
            SkipWhitespace();
            if (m_index >= m_json.size())
            {
                return false;
            }
            const char openingQuote = m_json[m_index];
            ++m_index;
            if (openingQuote != '"')
            {
                return false;
            }
            _outString.clear();
            while (m_index < m_json.size())
            {
                const unsigned char character = static_cast<unsigned char>(m_json[m_index++]);
                if (character == '"')
                {
                    return true;
                }
                if (character < 0x20)
                {
                    return false;
                }
                if (character != '\\')
                {
                    _outString.push_back(static_cast<char>(character));
                    continue;
                }
                if (m_index >= m_json.size())
                {
                    return false;
                }
                switch (m_json[m_index++])
                {
                case '"':
                    _outString.push_back('"');
                    break;
                case '\\':
                    _outString.push_back('\\');
                    break;
                case '/':
                    _outString.push_back('/');
                    break;
                case 'b':
                    _outString.push_back('\b');
                    break;
                case 'f':
                    _outString.push_back('\f');
                    break;
                case 'n':
                    _outString.push_back('\n');
                    break;
                case 'r':
                    _outString.push_back('\r');
                    break;
                case 't':
                    _outString.push_back('\t');
                    break;
                case 'u':
                {
                    uint32_t codePoint = 0;
                    if (!ParseUnicodeCodeUnit(codePoint))
                    {
                        return false;
                    }
                    if (codePoint >= 0xD800 && codePoint <= 0xDBFF)
                    {
                        // 上位サロゲートの直後には、下位サロゲートのエスケープが必要です。
                        if (m_index + 2 > m_json.size())
                        {
                            return false;
                        }
                        const char escapePrefix = m_json[m_index];
                        ++m_index;
                        if (escapePrefix != '\\')
                        {
                            return false;
                        }
                        // '\\' が正しい場合だけ次の文字を消費します。不正入力で読み進める位置も維持します。
                        const char escapeKind = m_json[m_index];
                        ++m_index;
                        if (escapeKind != 'u')
                        {
                            return false;
                        }
                        uint32_t lowSurrogate = 0;
                        if (!ParseUnicodeCodeUnit(lowSurrogate))
                        {
                            return false;
                        }
                        if (lowSurrogate < 0xDC00 || lowSurrogate > 0xDFFF)
                        {
                            return false;
                        }
                        codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (lowSurrogate - 0xDC00);
                    }
                    else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF)
                    {
                        return false;
                    }
                    AppendUtf8(codePoint, _outString);
                    break;
                }
                default: return false;
                }
            }
            return false;
        }

        /** @brief models配列を読み込みます。 @param[out] _outEntries 読み込んだモデル履歴です。 @return 読み込めた場合はtrueです。 */
        bool ParseModels(std::vector<EditorModelEntry>& _outEntries)
        {
            if (!Consume('['))
            {
                return false;
            }
            SkipWhitespace();
            if (Consume(']'))
            {
                return true;
            }
            while (true)
            {
                std::string modelPath;
                if (!ParseString(modelPath))
                {
                    return false;
                }
                _outEntries.push_back({ std::move(modelPath) });
                SkipWhitespace();
                if (Consume(']'))
                {
                    return true;
                }
                if (!Consume(','))
                {
                    return false;
                }
            }
        }

        const std::string& m_json; //!< 解析対象のJSONです。
        std::size_t m_index = 0; //!< 現在の解析位置です。
    };
}

// モデル履歴を読み込む関数
EditorModelHistoryStore::EditorModelHistoryStore(std::filesystem::path _filePath)
    : m_filePath(DataPathResolver::Resolve(std::move(_filePath)))
{
    Load();
}

// 登録済みモデルを追加順で取得する関数
const std::vector<EditorModelEntry>& EditorModelHistoryStore::GetEntries() const
{
    return m_entries;
}

// モデルを履歴へ追加する関数
bool EditorModelHistoryStore::Add(const std::string& _modelPath)
{
    if (_modelPath.empty() || Contains(_modelPath))
    {
        return false;
    }
    m_entries.push_back({ _modelPath });
    return true;
}

// モデルを履歴から削除する関数
bool EditorModelHistoryStore::Remove(const std::string& _modelPath)
{
    if (_modelPath.empty())
    {
        return false;
    }
    const std::string key = ResourcePaths::NormalizeKey(_modelPath);
    const auto found = std::find_if(m_entries.begin(), m_entries.end(), [&key](const EditorModelEntry& _entry)
    {
        return ResourcePaths::NormalizeKey(_entry.m_modelPath) == key;
    });
    if (found == m_entries.end())
    {
        return false;
    }
    m_entries.erase(found);
    return true;
}

// モデルが履歴にあるか確認する関数
bool EditorModelHistoryStore::Contains(const std::string& _modelPath) const
{
    if (_modelPath.empty())
    {
        return false;
    }
    const std::string key = ResourcePaths::NormalizeKey(_modelPath);
    return std::any_of(m_entries.begin(), m_entries.end(), [&key](const EditorModelEntry& _entry)
    {
        return ResourcePaths::NormalizeKey(_entry.m_modelPath) == key;
    });
}

// ゲーム側で選択したモデルパスを設定する関数
void EditorModelHistoryStore::SetGameModelPath(const std::string& _modelPath)
{
    m_gameModelPath = _modelPath;
}

// ゲーム側で選択したモデルパスを取得する関数
const std::string& EditorModelHistoryStore::GetGameModelPath() const
{
    return m_gameModelPath;
}

// 履歴をJSONファイルへ保存する関数
bool EditorModelHistoryStore::Save() const
{
    if (m_filePath.has_parent_path())
    {
        std::error_code errorCode;
        std::filesystem::create_directories(m_filePath.parent_path(), errorCode);
        if (errorCode)
        {
            return false;
        }
    }

    const std::filesystem::path temporaryPath = BuildTemporaryPath(m_filePath);
    std::error_code errorCode;
    std::filesystem::remove(temporaryPath, errorCode);
    errorCode.clear();
    {
        std::ofstream output(temporaryPath, std::ios::trunc | std::ios::binary);
        if (!output)
        {
            std::filesystem::remove(temporaryPath, errorCode);
            return false;
        }
        output << "{\n  \"models\": [";
        for (std::size_t index = 0; index < m_entries.size(); ++index)
        {
            if (index == 0)
            {
                output << "\n    \"";
            }
            else
            {
                output << ",\n    \"";
            }
            output << EscapeJsonString(m_entries[index].m_modelPath) << "\"";
        }
        if (m_entries.empty())
        {
            output << "]";
        }
        else
        {
            output << "\n  ]";
        }
        output << ",\n  \"gameModel\": \"" << EscapeJsonString(m_gameModelPath) << "\"\n}\n";
        output.flush();
        output.close();
        if (output.fail())
        {
            std::filesystem::remove(temporaryPath, errorCode);
            return false;
        }
    }

    if (!MoveFileExW(
            temporaryPath.c_str(),
            m_filePath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        std::filesystem::remove(temporaryPath, errorCode);
        return false;
    }
    return true;
}

// JSONファイルから履歴を読み込む関数
void EditorModelHistoryStore::Load()
{
    m_entries.clear();
    m_gameModelPath.clear();
    std::ifstream input(m_filePath, std::ios::binary);
    if (!input)
    {
        return;
    }

    const std::string json{ std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    std::vector<EditorModelEntry> loadedEntries;
    std::string loadedGameModelPath;
    try
    {
        JsonParser parser(json);
        if (!parser.Parse(loadedEntries, loadedGameModelPath))
        {
            return;
        }
        for (const EditorModelEntry& entry : loadedEntries)
        {
            Add(entry.m_modelPath);
        }
        m_gameModelPath = std::move(loadedGameModelPath);
    }
    catch (const std::filesystem::filesystem_error&)
    {
        m_entries.clear();
        m_gameModelPath.clear();
    }
}

// モデル履歴をコンボ表示用の名前へ変換する関数
std::vector<std::string> BuildModelDisplayNames(const std::vector<EditorModelEntry>& _entries)
{
    std::vector<std::filesystem::path> paths;
    std::vector<std::string> names;
    std::unordered_map<std::string, std::size_t> filenameCounts;
    paths.reserve(_entries.size());
    names.reserve(_entries.size());

    for (const EditorModelEntry& entry : _entries)
    {
        paths.emplace_back(entry.m_modelPath);
        const std::string filename = paths.back().stem().generic_string();
        if (filename.empty())
        {
            names.push_back(paths.back().filename().generic_string());
        }
        else
        {
            names.push_back(filename);
        }
        ++filenameCounts[names.back()];
    }

    std::unordered_map<std::string, std::size_t> parentLabelCounts;
    for (std::size_t index = 0; index < names.size(); ++index)
    {
        if (filenameCounts[names[index]] <= 1)
        {
            continue;
        }
        const std::string parent = paths[index].parent_path().filename().generic_string();
        ++parentLabelCounts[names[index] + '\n' + parent];
    }

    for (std::size_t index = 0; index < names.size(); ++index)
    {
        if (filenameCounts[names[index]] <= 1)
        {
            continue;
        }
        const std::string parent = paths[index].parent_path().filename().generic_string();
        if (parentLabelCounts[names[index] + '\n' + parent] <= 1)
        {
            names[index] += " (" + parent + ')';
        }
        else
        {
            names[index] += " (" + paths[index].generic_string() + ')';
        }
    }

    std::unordered_map<std::string, std::size_t> labelCounts;
    for (const std::string& name : names)
    {
        ++labelCounts[name];
    }
    for (std::size_t index = 0; index < names.size(); ++index)
    {
        if (labelCounts[names[index]] > 1)
        {
            names[index] += " (" + paths[index].generic_string() + ')';
        }
    }

    std::unordered_map<std::string, std::size_t> finalCounts;
    for (const std::string& name : names)
    {
        ++finalCounts[name];
    }
    std::unordered_map<std::string, std::size_t> occurrences;
    for (std::string& name : names)
    {
        if (finalCounts[name] > 1)
        {
            name += " [" + std::to_string(++occurrences[name]) + ']';
        }
    }
    return names;
}
