#include "JsonStoreSupport.h"

#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>

#ifdef _WIN32
#include <Windows.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <cstdio>
#endif

namespace
{
    constexpr std::size_t MAX_JSON_DEPTH = 64;
    std::atomic<unsigned long> g_temporaryCounter{};

    /** @brief JSONで許可する空白か判定します。 */
    bool IsJsonWhitespace(char _character)
    {
        return _character == ' ' || _character == '\t'
            || _character == '\r' || _character == '\n';
    }

    /** @brief UTF-8へUnicodeコードポイントを追加します。 */
    bool AppendUtf8(std::uint32_t _codePoint, std::string& _output)
    {
        if (_codePoint > 0x10ffff || (_codePoint >= 0xd800 && _codePoint <= 0xdfff))
        {
            return false;
        }
        if (_codePoint < 0x80)
        {
            _output.push_back(static_cast<char>(_codePoint));
        }
        else if (_codePoint < 0x800)
        {
            _output.push_back(static_cast<char>(0xc0 | (_codePoint >> 6)));
            _output.push_back(static_cast<char>(0x80 | (_codePoint & 0x3f)));
        }
        else if (_codePoint < 0x10000)
        {
            _output.push_back(static_cast<char>(0xe0 | (_codePoint >> 12)));
            _output.push_back(static_cast<char>(0x80 | ((_codePoint >> 6) & 0x3f)));
            _output.push_back(static_cast<char>(0x80 | (_codePoint & 0x3f)));
        }
        else
        {
            _output.push_back(static_cast<char>(0xf0 | (_codePoint >> 18)));
            _output.push_back(static_cast<char>(0x80 | ((_codePoint >> 12) & 0x3f)));
            _output.push_back(static_cast<char>(0x80 | ((_codePoint >> 6) & 0x3f)));
            _output.push_back(static_cast<char>(0x80 | (_codePoint & 0x3f)));
        }
        return true;
    }

    /** @brief 生UTF-8の先頭バイトと後続バイトを検証して追加します。 */
    bool AppendRawUtf8(
        unsigned char _first,
        const std::string& _text,
        std::size_t& _position,
        std::string& _output)
    {
        int continuationCount = 0;
        std::uint32_t codePoint = 0;
        if (_first >= 0xc2 && _first <= 0xdf)
        {
            continuationCount = 1;
            codePoint = _first & 0x1f;
        }
        else if (_first >= 0xe0 && _first <= 0xef)
        {
            continuationCount = 2;
            codePoint = _first & 0x0f;
        }
        else if (_first >= 0xf0 && _first <= 0xf4)
        {
            continuationCount = 3;
            codePoint = _first & 0x07;
        }
        else
        {
            return false;
        }
        if (_position + continuationCount > _text.size())
        {
            return false;
        }
        for (int index = 0; index < continuationCount; ++index)
        {
            const unsigned char continuation = static_cast<unsigned char>(_text[_position++]);
            if ((continuation & 0xc0) != 0x80)
            {
                return false;
            }
            codePoint = (codePoint << 6) | (continuation & 0x3f);
        }
        std::uint32_t minimum = 0x10000;
        if (continuationCount == 1)
        {
            minimum = 0x80;
        }
        else if (continuationCount == 2)
        {
            minimum = 0x800;
        }
        // より短いバイト列で表せる値を、冗長なUTF-8として受け付けないようにします。
        if (codePoint < minimum)
        {
            return false;
        }
        return AppendUtf8(codePoint, _output);
    }

    /** @brief JSON文字列を解析する内部クラスです。 */
    class Parser
    {
    public:
        /** @brief 入力JSONを設定します。 */
        explicit Parser(const std::string& _text) : m_text(_text) {}

        /** @brief JSON全体を解析します。 */
        bool Parse(JsonStoreSupport::Value& _result)
        {
            if (m_text.size() >= 3
                && static_cast<unsigned char>(m_text[0]) == 0xef
                && static_cast<unsigned char>(m_text[1]) == 0xbb
                && static_cast<unsigned char>(m_text[2]) == 0xbf)
            {
                m_position = 3;
            }
            if (!ParseValue(_result, 0))
            {
                return false;
            }
            SkipWhitespace();
            return m_position == m_text.size();
        }

    private:
        /** @brief JSONの空白を読み飛ばします。 */
        void SkipWhitespace()
        {
            while (m_position < m_text.size() && IsJsonWhitespace(m_text[m_position]))
            {
                ++m_position;
            }
        }

        /** @brief 指定したJSON記号を読み込みます。 */
        bool Consume(char _expected)
        {
            SkipWhitespace();
            if (m_position >= m_text.size() || m_text[m_position] != _expected)
            {
                return false;
            }
            ++m_position;
            return true;
        }

        /** @brief 16進4桁を読み込みます。 */
        bool ReadHex4(std::uint32_t& _value)
        {
            if (m_position + 4 > m_text.size())
            {
                return false;
            }
            _value = 0;
            for (int index = 0; index < 4; ++index)
            {
                const char character = m_text[m_position++];
                _value <<= 4;
                if (character >= '0' && character <= '9')
                {
                    _value |= character - '0';
                }
                else if (character >= 'a' && character <= 'f')
                {
                    _value |= character - 'a' + 10;
                }
                else if (character >= 'A' && character <= 'F')
                {
                    _value |= character - 'A' + 10;
                }
                else
                {
                    return false;
                }
            }
            return true;
        }

        /** @brief JSON文字列をUTF-8文字列へ読み込みます。 */
        bool ReadString(std::string& _output)
        {
            if (!Consume('"'))
            {
                return false;
            }
            _output.clear();
            while (m_position < m_text.size())
            {
                const char character = m_text[m_position++];
                if (character == '"')
                {
                    return true;
                }
                if (static_cast<unsigned char>(character) < 0x20)
                {
                    return false;
                }
                if (character != '\\')
                {
                    if (static_cast<unsigned char>(character) < 0x80)
                    {
                        _output.push_back(character);
                    }
                    else if (!AppendRawUtf8(
                        static_cast<unsigned char>(character), m_text, m_position, _output))
                    {
                        return false;
                    }
                    continue;
                }
                if (m_position == m_text.size())
                {
                    return false;
                }
                const char escaped = m_text[m_position++];
                if (escaped == 'u')
                {
                    std::uint32_t codePoint = 0;
                    if (!ReadHex4(codePoint))
                    {
                        return false;
                    }
                    if (codePoint >= 0xd800 && codePoint <= 0xdbff)
                    {
                        if (m_position + 2 > m_text.size())
                        {
                            return false;
                        }
                        const char escapePrefix = m_text[m_position];
                        ++m_position;
                        if (escapePrefix != '\\')
                        {
                            return false;
                        }
                        // '\\' が正しい場合だけ次の文字を消費します。不正入力で読み進める位置も維持します。
                        const char escapeKind = m_text[m_position];
                        ++m_position;
                        if (escapeKind != 'u')
                        {
                            return false;
                        }
                        std::uint32_t low = 0;
                        if (!ReadHex4(low))
                        {
                            return false;
                        }
                        if (low < 0xdc00 || low > 0xdfff)
                        {
                            return false;
                        }
                        codePoint = 0x10000 + ((codePoint - 0xd800) << 10) + low - 0xdc00;
                    }
                    else if (codePoint >= 0xdc00 && codePoint <= 0xdfff)
                    {
                        // 下位サロゲート単独では文字を構成できません。
                        return false;
                    }
                    if (!AppendUtf8(codePoint, _output))
                    {
                        return false;
                    }
                    continue;
                }
                switch (escaped)
                {
                case '"':
                    _output.push_back('"');
                    break;
                case '\\':
                    _output.push_back('\\');
                    break;
                case '/':
                    _output.push_back('/');
                    break;
                case 'b':
                    _output.push_back('\b');
                    break;
                case 'f':
                    _output.push_back('\f');
                    break;
                case 'n':
                    _output.push_back('\n');
                    break;
                case 'r':
                    _output.push_back('\r');
                    break;
                case 't':
                    _output.push_back('\t');
                    break;
                default: return false;
                }
            }
            return false;
        }

        /** @brief JSON数値を厳密に読み込みます。 */
        bool ReadNumber(JsonStoreSupport::Value& _output)
        {
            const std::size_t begin = m_position;
            if (m_position < m_text.size() && m_text[m_position] == '-')
            {
                ++m_position;
            }
            if (m_position == m_text.size())
            {
                return false;
            }
            if (m_text[m_position] == '0')
            {
                ++m_position;
            }
            else
            {
                if (m_text[m_position] < '1' || m_text[m_position] > '9')
                {
                    return false;
                }
                while (m_position < m_text.size() && m_text[m_position] >= '0' && m_text[m_position] <= '9')
                {
                    ++m_position;
                }
            }
            if (!ReadFraction())
            {
                return false;
            }
            if (!ReadExponent())
            {
                return false;
            }
            const char* first = m_text.data() + begin;
            const char* last = m_text.data() + m_position;
            const auto conversion = std::from_chars(first, last, _output.m_number);
            if (conversion.ec != std::errc{} || conversion.ptr != last || !std::isfinite(_output.m_number))
            {
                return false;
            }
            _output.m_type = JsonStoreSupport::Value::TYPE::NUMBER;
            return true;
        }

        /** @brief 数値の小数部を読み込みます。 */
        bool ReadFraction()
        {
            if (m_position >= m_text.size() || m_text[m_position] != '.')
            {
                return true;
            }
            ++m_position;
            const std::size_t digits = m_position;
            while (m_position < m_text.size() && m_text[m_position] >= '0' && m_text[m_position] <= '9')
            {
                ++m_position;
            }
            return digits != m_position;
        }

        /** @brief 数値の指数部を読み込みます。 */
        bool ReadExponent()
        {
            if (m_position >= m_text.size() || (m_text[m_position] != 'e' && m_text[m_position] != 'E'))
            {
                return true;
            }
            ++m_position;
            if (m_position < m_text.size() && (m_text[m_position] == '+' || m_text[m_position] == '-'))
            {
                ++m_position;
            }
            const std::size_t digits = m_position;
            while (m_position < m_text.size() && m_text[m_position] >= '0' && m_text[m_position] <= '9')
            {
                ++m_position;
            }
            return digits != m_position;
        }

        /** @brief JSON配列を読み込みます。 */
        bool ReadArray(JsonStoreSupport::Value& _output, std::size_t _depth)
        {
            _output = {};
            _output.m_type = JsonStoreSupport::Value::TYPE::ARRAY;
            ++m_position;
            SkipWhitespace();
            if (m_position < m_text.size() && m_text[m_position] == ']')
            {
                ++m_position;
                return true;
            }
            for (;;)
            {
                JsonStoreSupport::Value child;
                if (!ParseValue(child, _depth + 1))
                {
                    return false;
                }
                _output.m_array.push_back(std::move(child));
                SkipWhitespace();
                if (m_position < m_text.size() && m_text[m_position] == ']')
                {
                    ++m_position;
                    return true;
                }
                if (!Consume(','))
                {
                    return false;
                }
            }
        }

        /** @brief JSONオブジェクトを読み込みます。 */
        bool ReadObject(JsonStoreSupport::Value& _output, std::size_t _depth)
        {
            _output = {};
            _output.m_type = JsonStoreSupport::Value::TYPE::OBJECT;
            ++m_position;
            SkipWhitespace();
            if (m_position < m_text.size() && m_text[m_position] == '}')
            {
                ++m_position;
                return true;
            }
            for (;;)
            {
                std::string key;
                JsonStoreSupport::Value child;
                if (!ReadString(key))
                {
                    return false;
                }
                if (!Consume(':'))
                {
                    return false;
                }
                if (!ParseValue(child, _depth + 1))
                {
                    return false;
                }
                _output.m_object[std::move(key)] = std::move(child);
                SkipWhitespace();
                if (m_position < m_text.size() && m_text[m_position] == '}')
                {
                    ++m_position;
                    return true;
                }
                if (!Consume(','))
                {
                    return false;
                }
            }
        }

        /** @brief JSON値を再帰的に読み込みます。 */
        bool ParseValue(JsonStoreSupport::Value& _output, std::size_t _depth)
        {
            // 極端に深い入力による再帰の増加を制限します。
            if (_depth > MAX_JSON_DEPTH)
            {
                return false;
            }
            SkipWhitespace();
            if (m_position == m_text.size())
            {
                return false;
            }
            if (m_text[m_position] == '"')
            {
                _output.m_type = JsonStoreSupport::Value::TYPE::STRING;
                return ReadString(_output.m_string);
            }
            if (m_text[m_position] == '{')
            {
                return ReadObject(_output, _depth);
            }
            if (m_text[m_position] == '[')
            {
                return ReadArray(_output, _depth);
            }
            if (m_text.compare(m_position, 4, "true") == 0)
            {
                m_position += 4;
                _output.m_type = JsonStoreSupport::Value::TYPE::BOOL;
                _output.m_boolean = true;
                return true;
            }
            if (m_text.compare(m_position, 5, "false") == 0)
            {
                m_position += 5;
                _output.m_type = JsonStoreSupport::Value::TYPE::BOOL;
                _output.m_boolean = false;
                return true;
            }
            if (m_text.compare(m_position, 4, "null") == 0)
            {
                m_position += 4;
                _output = {};
                return true;
            }
            return ReadNumber(_output);
        }

        const std::string& m_text;
        std::size_t m_position = 0;
    };
}

/** @brief JSON文字列をエスケープします。 */
std::string JsonStoreSupport::Escape(const std::string& _value)
{
    constexpr char HEX[] = "0123456789abcdef";
    std::string result;
    for (unsigned char character : _value)
    {
        if (character == '\\')
        {
            result += "\\\\";
        }
        else if (character == '"')
        {
            result += "\\\"";
        }
        else if (character == '\n')
        {
            result += "\\n";
        }
        else if (character == '\r')
        {
            result += "\\r";
        }
        else if (character == '\t')
        {
            result += "\\t";
        }
        else if (character < 0x20)
        {
            result += "\\u00";
            result.push_back(HEX[character >> 4]);
            result.push_back(HEX[character & 15]);
        }
        else
        {
            result.push_back(static_cast<char>(character));
        }
    }
    return result;
}

/** @brief JSONテキストを解析します。 */
bool JsonStoreSupport::Parse(const std::string& _text, Value& _result)
{
    return Parser(_text).Parse(_result);
}
/** @brief オブジェクトの文字列プロパティを取得します。 */
const std::string* JsonStoreSupport::String(const Value& _object, const char* _key)
{
    const auto found = _object.m_object.find(_key);
    if (found != _object.m_object.end() && found->second.m_type == Value::TYPE::STRING)
    {
        return &found->second.m_string;
    }
    return nullptr;
}
/** @brief オブジェクトのboolプロパティを取得します。 */
const bool* JsonStoreSupport::Bool(const Value& _object, const char* _key)
{
    const auto found = _object.m_object.find(_key);
    if (found != _object.m_object.end() && found->second.m_type == Value::TYPE::BOOL)
    {
        return &found->second.m_boolean;
    }
    return nullptr;
}
/** @brief オブジェクトの有限な数値プロパティを取得します。 */
bool JsonStoreSupport::Number(const Value& _object, const char* _key, float& _result)
{
    const auto found = _object.m_object.find(_key);
    if (found == _object.m_object.end() || found->second.m_type != Value::TYPE::NUMBER
        || !std::isfinite(found->second.m_number))
    {
        return false;
    }
    _result = static_cast<float>(found->second.m_number);
    return std::isfinite(_result);
}
/** @brief 三要素数値配列を取得します。 */
bool JsonStoreSupport::Vector3(const Value& _object, const char* _key, float& _x, float& _y, float& _z)
{
    const auto found = _object.m_object.find(_key);
    if (found == _object.m_object.end() || found->second.m_type != Value::TYPE::ARRAY
        || found->second.m_array.size() != 3)
    {
        return false;
    }
    const auto& values = found->second.m_array;
    if (values[0].m_type != Value::TYPE::NUMBER || values[1].m_type != Value::TYPE::NUMBER
        || values[2].m_type != Value::TYPE::NUMBER)
    {
        return false;
    }
    _x = static_cast<float>(values[0].m_number);
    _y = static_cast<float>(values[1].m_number);
    _z = static_cast<float>(values[2].m_number);
    return std::isfinite(_x) && std::isfinite(_y) && std::isfinite(_z);
}
/** @brief 一意な一時パスへ書き込み後、置換保存します。 */
bool JsonStoreSupport::WriteAtomically(const std::filesystem::path& _path, const std::string& _contents)
{
    std::error_code error;
    if (_path.has_parent_path())
    {
        std::filesystem::create_directories(_path.parent_path(), error);
        if (error)
        {
            return false;
        }
    }
#ifdef _WIN32
    const std::filesystem::path temporary = _path.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++g_temporaryCounter);
#else
    const std::filesystem::path temporary = _path.string() + ".tmp." + std::to_string(getpid()) + "." + std::to_string(++g_temporaryCounter);
#endif
#ifdef _WIN32
    HANDLE handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    DWORD written = 0;
    const BOOL wrote = WriteFile(handle, _contents.data(), static_cast<DWORD>(_contents.size()), &written, nullptr);
    const BOOL flushed = FlushFileBuffers(handle);
    CloseHandle(handle);
    // 全内容を書き込めた場合だけ置換し、失敗時は元の設定ファイルを残します。
    bool isReplaced = false;
    if (wrote && flushed && written == _contents.size())
    {
        isReplaced = MoveFileExW(temporary.c_str(), _path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (!isReplaced)
    {
        std::filesystem::remove(temporary, error);
        return false;
    }
#else
    const int descriptor = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (descriptor < 0)
    {
        return false;
    }
    std::size_t total = 0;
    while (total < _contents.size())
    {
        const ssize_t written = write(descriptor, _contents.data() + total, _contents.size() - total);
        if (written < 0 && errno == EINTR)
        {
            continue;
        }
        if (written <= 0)
        {
            break;
        }
        total += static_cast<std::size_t>(written);
    }
    const bool isFlushed = fsync(descriptor) == 0;
    const bool isClosed = close(descriptor) == 0;
    bool isReplaced = false;
    if (total == _contents.size() && isFlushed && isClosed)
    {
        isReplaced = rename(temporary.c_str(), _path.c_str()) == 0;
    }
    if (!isReplaced)
    {
        std::filesystem::remove(temporary, error);
        return false;
    }
    std::filesystem::path parent = _path.parent_path();
    if (parent.empty())
    {
        parent = ".";
    }
    const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0)
    {
        return false;
    }
    const bool isDirectoryFlushed = fsync(directory) == 0;
    close(directory);
    return isDirectoryFlushed;
#endif
    return true;
}

