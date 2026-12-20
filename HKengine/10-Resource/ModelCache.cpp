#include "ModelCache.h"

#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_map>

#include "10-Resource/ResourcePaths.h"
#include "13-Render/Core/Model.h"

namespace
{
    std::unordered_map<std::string, std::weak_ptr<Model>> g_models;
}

std::string ModelCache::detail::MakeKey(
    const std::filesystem::path& _filePath,
    const LoadParams& _params)
{
    std::ostringstream stream;
    stream << ResourcePaths::NormalizeKey(_filePath)
        << '|' << std::setprecision((std::numeric_limits<float>::max_digits10)) << _params.m_scaleBase
        << '|' << static_cast<int>(_params.m_flipToLeftHanded)
        << '|' << static_cast<int>(_params.m_simple)
        << '|' << static_cast<int>(_params.m_preTransformVertices);
    return stream.str();
}

std::shared_ptr<Model> ModelCache::GetOrLoad(
    const std::filesystem::path& _filePath,
    const LoadParams& _params,
    std::function<void()> _onProgress)
{
    const std::string key = detail::MakeKey(_filePath, _params);
    const auto found = g_models.find(key);
    if (found != g_models.end())
    {
        if (std::shared_ptr<Model> cached = found->second.lock())
        {
            return cached;
        }
    }
    auto model = std::make_shared<Model>();
    if (!model->Load(
        _filePath.string().c_str(),
        _params.m_scaleBase,
        _params.m_flipToLeftHanded,
        _params.m_simple,
        _params.m_preTransformVertices,
        _onProgress))
    {
        return nullptr;
    }
    g_models[key] = model;
    return model;
}

/** @brief 指定されたモデルの弱参照だけを破棄します。 @param[in] _filePath 解決済みパスです。 @param[in] _params 読み込み条件です。 */
void ModelCache::Invalidate(const std::filesystem::path& _filePath, const LoadParams& _params)
{
    g_models.erase(detail::MakeKey(_filePath, _params));
}

/** @brief キャッシュの弱参照をすべて破棄します。 */
void ModelCache::Clear()
{
    g_models.clear();
}
