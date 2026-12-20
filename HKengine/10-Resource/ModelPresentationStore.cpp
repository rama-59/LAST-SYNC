#include "ModelPresentationStore.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>
#include <vector>

#include "10-Resource/ResourcePaths.h"
#include "08-Platform/DataPathResolver.h"
#include "10-Resource/JsonStoreSupport.h"

namespace
{
    constexpr char JSON_HEADER[] = "{\n";

    // 表示補正値が有限で利用可能か確認する関数
    bool IsFinitePresentation(const ModelPresentation& _presentation)
    {
        return std::isfinite(_presentation.m_positionOffset.x)
            && std::isfinite(_presentation.m_positionOffset.y)
            && std::isfinite(_presentation.m_positionOffset.z)
            && std::isfinite(_presentation.m_yawOffsetDegrees)
            && std::isfinite(_presentation.m_uniformScale)
            && _presentation.m_uniformScale > 0.0f;
    }
}

// 表示補正ストアを読み込む関数
ModelPresentationStore::ModelPresentationStore(std::filesystem::path _filePath)
    : m_filePath(DataPathResolver::Resolve(std::move(_filePath)))
{
    Load();
}

// モデルパスに対応する表示補正値を検索する関数
const ModelPresentation* ModelPresentationStore::Find(const std::string& _modelPath) const
{
    const auto found = m_presentations.find(ResourcePaths::NormalizeKey(_modelPath));
    if (found == m_presentations.end())
    {
        return nullptr;
    }
    return &found->second;
}

// モデルパスへ表示補正値を登録する関数
void ModelPresentationStore::Upsert(
    const std::string& _modelPath,
    const ModelPresentation& _presentation)
{
    if (_modelPath.empty() || !IsFinitePresentation(_presentation))
    {
        return;
    }
    m_presentations[ResourcePaths::NormalizeKey(_modelPath)] = _presentation;
}

// 表示補正値をJSONファイルへ保存する関数
bool ModelPresentationStore::Save() const
{
    std::vector<std::string> keys;
    keys.reserve(m_presentations.size());
    for (const auto& [key, presentation] : m_presentations)
    {
        (void)presentation;
        keys.push_back(key);
    }
    std::sort(keys.begin(), keys.end());

    std::ostringstream output;

    output << JSON_HEADER << std::setprecision(9);
    for (std::size_t index = 0; index < keys.size(); ++index)
    {
        const auto& key = keys[index];
        const ModelPresentation& presentation = m_presentations.at(key);
        output << "  \"" << JsonStoreSupport::Escape(key) << "\": {\n"
            << "    \"positionOffset\": ["
            << presentation.m_positionOffset.x << ", "
            << presentation.m_positionOffset.y << ", "
            << presentation.m_positionOffset.z << "],\n"
            << "    \"yawOffsetDegrees\": " << presentation.m_yawOffsetDegrees << ",\n"
            << "    \"uniformScale\": " << presentation.m_uniformScale << "\n"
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

// JSONファイルから表示補正値を読み込む関数
void ModelPresentationStore::Load()
{
    m_presentations.clear();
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
    for (const auto& [key, entry] : root.m_object)
    {
        ModelPresentation presentation;
        if (entry.m_type != JsonStoreSupport::Value::TYPE::OBJECT)
        {
            continue;
        }
        if (!JsonStoreSupport::Vector3(entry, "positionOffset", presentation.m_positionOffset.x, presentation.m_positionOffset.y, presentation.m_positionOffset.z))
        {
            continue;
        }
        if (!JsonStoreSupport::Number(entry, "yawOffsetDegrees", presentation.m_yawOffsetDegrees))
        {
            continue;
        }
        if (!JsonStoreSupport::Number(entry, "uniformScale", presentation.m_uniformScale))
        {
            continue;
        }
        Upsert(key, presentation);
    }
}
