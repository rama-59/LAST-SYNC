#include "BoneCorrectionStore.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>
#include <vector>

#include "08-Platform/DataPathResolver.h"
#include "10-Resource/ResourcePaths.h"
#include "10-Resource/JsonStoreSupport.h"

namespace
{

    // ボーン名を大文字小文字を区別しない保存形式へ変換する関数
    std::string NormalizeBoneName(const std::string& _boneName)
    {
        std::string normalized = _boneName;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(),
            [](unsigned char _character)
            {
                return static_cast<char>(std::tolower(_character));
            });
        return normalized;
    }

    // ボーン補正値が有限か確認する関数
    bool IsFiniteBoneCorrection(const BoneCorrection& _correction)
    {
        return std::isfinite(_correction.m_positionOffset.x)
            && std::isfinite(_correction.m_positionOffset.y)
            && std::isfinite(_correction.m_positionOffset.z)
            && std::isfinite(_correction.m_rotationEulerDegrees.x)
            && std::isfinite(_correction.m_rotationEulerDegrees.y)
            && std::isfinite(_correction.m_rotationEulerDegrees.z);
    }
}

// ボーン補正ストアを読み込む関数
BoneCorrectionStore::BoneCorrectionStore(std::filesystem::path _filePath)
    : m_filePath(DataPathResolver::Resolve(std::move(_filePath)))
{
    Load();
}

// モデルパスとボーン名から正規化済みキーを作成する関数
std::string BoneCorrectionStore::MakeKey(
    const std::string& _modelPath,
    const std::string& _boneName)
{
    return ResourcePaths::NormalizeKey(_modelPath) + '|'
        + NormalizeBoneName(_boneName);
}

// モデルパスとボーン名に対応する補正を検索する関数
const BoneCorrection* BoneCorrectionStore::Find(
    const std::string& _modelPath,
    const std::string& _boneName) const
{
    const auto found = m_corrections.find(MakeKey(_modelPath, _boneName));
    if (found == m_corrections.end())
    {
        return nullptr;
    }
    return &found->second;
}

// モデルパスとボーン名へ補正を登録または更新する関数
void BoneCorrectionStore::Upsert(
    const std::string& _modelPath,
    const std::string& _boneName,
    const BoneCorrection& _correction)
{
    if (_modelPath.empty() || _boneName.empty() || !IsFiniteBoneCorrection(_correction))
    {
        return;
    }
    m_corrections[MakeKey(_modelPath, _boneName)] = _correction;
}

// モデルパスとボーン名の補正を削除する関数
bool BoneCorrectionStore::Remove(
    const std::string& _modelPath,
    const std::string& _boneName)
{
    return m_corrections.erase(MakeKey(_modelPath, _boneName)) > 0;
}

// ボーン補正値をJSONファイルへ保存する関数
bool BoneCorrectionStore::Save() const
{
    std::vector<std::string> keys;
    keys.reserve(m_corrections.size());
    for (const auto& [key, correction] : m_corrections)
    {
        (void)correction;
        keys.push_back(key);
    }
    std::sort(keys.begin(), keys.end());

    std::ostringstream output;

    output << "{\n" << std::setprecision(9);
    for (std::size_t index = 0; index < keys.size(); ++index)
    {
        const BoneCorrection& correction = m_corrections.at(keys[index]);
        output << "  \"" << JsonStoreSupport::Escape(keys[index]) << "\": {\n"
            << "    \"positionOffset\": ["
            << correction.m_positionOffset.x << ", "
            << correction.m_positionOffset.y << ", "
            << correction.m_positionOffset.z << "],\n"
            << "    \"rotationEulerDegrees\": ["
            << correction.m_rotationEulerDegrees.x << ", "
            << correction.m_rotationEulerDegrees.y << ", "
            << correction.m_rotationEulerDegrees.z << "]\n"
            << "  }";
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

// JSONファイルからボーン補正値を読み込む関数
void BoneCorrectionStore::Load()
{
    m_corrections.clear();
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
        const std::size_t separator = rawKey.find_last_of('|');
        BoneCorrection correction;
        if (separator == std::string::npos || entry.m_type != JsonStoreSupport::Value::TYPE::OBJECT)
        {
            continue;
        }
        if (!JsonStoreSupport::Vector3(entry, "positionOffset", correction.m_positionOffset.x, correction.m_positionOffset.y, correction.m_positionOffset.z))
        {
            continue;
        }
        if (!JsonStoreSupport::Vector3(entry, "rotationEulerDegrees", correction.m_rotationEulerDegrees.x, correction.m_rotationEulerDegrees.y, correction.m_rotationEulerDegrees.z))
        {
            // 位置と回転が揃わない項目は、補正として登録しません。
            continue;
        }
        Upsert(rawKey.substr(0, separator), rawKey.substr(separator + 1), correction);
    }
}

