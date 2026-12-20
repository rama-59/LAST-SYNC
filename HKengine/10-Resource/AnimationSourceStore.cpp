#include "AnimationSourceStore.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>
#include <vector>

#include "08-Platform/DataPathResolver.h"
#include "10-Resource/ResourcePaths.h"
#include "10-Resource/JsonStoreSupport.h"

namespace
{
    /** @brief JSONキー用に文字列を小文字へ正規化します。 @param[in] _value 正規化する文字列です。 @return 小文字化した文字列です。 */
    std::string NormalizeCase(const std::string& _value)
    {
        std::string normalized = _value;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char _character)
        {
            return static_cast<char>(std::tolower(_character));
        });
        return normalized;
    }

}

// アニメーションソース設定を読み込む関数
AnimationSourceStore::AnimationSourceStore(std::filesystem::path _filePath)
    : m_filePath(DataPathResolver::Resolve(std::move(_filePath)))
{
    Load();
}

// モデルとクリップに対応するアニメーションソースを検索する関数
const AnimationSourceSetting* AnimationSourceStore::Find(
    const std::string& _modelPath,
    const std::string& _clipName) const
{
    if (_modelPath.empty() || _clipName.empty() || _clipName.find('|') != std::string::npos)
    {
        return nullptr;
    }

    const auto found = m_settings.find(MakeKey(_modelPath, _clipName));
    if (found == m_settings.end())
    {
        return nullptr;
    }
    return &found->second;
}

/** @brief 対象モデルの指定を正規化キー昇順で取得します。 @param[in] _modelPath 本体モデルです。 @return 設定のコピー一覧です。 */
std::vector<AnimationSourceSetting> AnimationSourceStore::CollectByModel(const std::string& _modelPath) const
{
    std::vector<AnimationSourceSetting> result;
    if (_modelPath.empty())
    {
        return result;
    }
    const std::string prefix = ResourcePaths::NormalizeKey(_modelPath) + '|';
    std::vector<std::string> keys;
    for (const auto& [key, setting] : m_settings)
    {
        if (key.starts_with(prefix))
        {
            keys.push_back(key);
        }
    }
    std::sort(keys.begin(), keys.end());
    for (const auto& key : keys)
    {
        result.push_back(m_settings.at(key));
    }
    return result;
}

// モデルとクリップに対応するアニメーションソースを登録する関数
void AnimationSourceStore::Upsert(
    const std::string& _modelPath,
    const AnimationSourceSetting& _setting)
{
    if (_modelPath.empty() || _setting.m_clipName.empty() || _setting.m_sourcePath.empty()
        || _setting.m_clipName.find('|') != std::string::npos)
    {
        return;
    }
    m_settings[MakeKey(_modelPath, _setting.m_clipName)] = _setting;
}

// モデルとクリップに対応するアニメーションソースを削除する関数
bool AnimationSourceStore::Remove(
    const std::string& _modelPath,
    const std::string& _clipName)
{
    if (_modelPath.empty() || _clipName.empty() || _clipName.find('|') != std::string::npos)
    {
        return false;
    }
    return m_settings.erase(MakeKey(_modelPath, _clipName)) != 0;
}

// アニメーションソース設定をJSONファイルへ保存する関数
bool AnimationSourceStore::Save() const
{
    std::vector<std::string> keys;
    keys.reserve(m_settings.size());
    for (const auto& [key, setting] : m_settings)
    {
        (void)setting;
        keys.push_back(key);
    }
    std::sort(keys.begin(), keys.end());

    std::ostringstream output;

    output << "{\n";
    for (std::size_t index = 0; index < keys.size(); ++index)
    {
        const AnimationSourceSetting& setting = m_settings.at(keys[index]);
        output << "  \"" << JsonStoreSupport::Escape(keys[index]) << "\": {\n"
            << "    \"clipName\": \"" << JsonStoreSupport::Escape(setting.m_clipName) << "\",\n"
            << "    \"sourcePath\": \"" << JsonStoreSupport::Escape(setting.m_sourcePath) << "\"\n"
            << "  }";
        // 最後の項目にはJSONの区切りカンマを付けません。
        if (index + 1 == keys.size())
        {
            output << "\n";
        }
        else
        {
            output << ",\n";
        }
    }
    output << "}\n";
    if (!output.good())
    {
        return false;
    }
    return JsonStoreSupport::WriteAtomically(m_filePath, output.str());
}

// JSONファイルからアニメーションソース設定を読み込む関数
void AnimationSourceStore::Load()
{
    m_settings.clear();

    std::ifstream input(m_filePath);
    if (!input)
    {
        return;
    }

    const std::string json{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    JsonStoreSupport::Value root;
    if (!JsonStoreSupport::Parse(json, root))
    {
        return;
    }
    if (root.m_type != JsonStoreSupport::Value::TYPE::OBJECT)
    {
        return;
    }
    for (const auto& [rawKey, entry] : root.m_object)
    {
        const std::size_t separator = rawKey.rfind('|');
        const std::string* clipName = nullptr;
        const std::string* sourcePath = nullptr;
        if (entry.m_type == JsonStoreSupport::Value::TYPE::OBJECT)
        {
            clipName = JsonStoreSupport::String(entry, "clipName");
            sourcePath = JsonStoreSupport::String(entry, "sourcePath");
        }
        // 必須のキーと文字列が揃わない項目だけを読み飛ばします。
        if (separator == std::string::npos || clipName == nullptr || sourcePath == nullptr)
        {
            continue;
        }
        Upsert(rawKey.substr(0, separator), { *clipName, *sourcePath });
    }
}

// モデルとクリップから保存用キーを作成する関数
std::string AnimationSourceStore::MakeKey(
    const std::string& _modelPath,
    const std::string& _clipName)
{
    return ResourcePaths::NormalizeKey(_modelPath) + '|' + NormalizeCase(_clipName);
}
