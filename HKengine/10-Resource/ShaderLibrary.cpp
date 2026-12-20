#include "ShaderLibrary.h"

#include "08-Platform/DataPathResolver.h"
#include "ShaderIncludeHandler.h"
#include "13-Render/Core/Shader.h"

#include <fstream>
#include <map>
#include <sstream>
#include <utility>

namespace
{
    struct CacheEntry
    {
        std::string m_name;
        SHADER_STAGE m_stage;
        std::shared_ptr<Shader> m_shader;
    };

    std::map<std::string, CacheEntry> g_cache;
    std::string g_lastError;

    /**
     * @brief シェーダー名をキャッシュキーへ変換します。
     * @param[in] _shaderName シェーダー名です。
     * @param[in] _stage シェーダーステージです。
     * @return キャッシュキーです。
     */
    std::string MakeCacheKey(const std::string& _shaderName, SHADER_STAGE _stage)
    {
        return std::to_string(static_cast<int>(_stage)) + ":" + _shaderName;
    }

    /**
     * @brief HLSLファイルを読み込みます。
     * @param[in] _path 読み込むファイルです。
     * @param[out] _source 読み込んだソースです。
     * @return 成功時はtrueです。
     */
    bool ReadSource(const std::filesystem::path& _path, std::string& _source)
    {
        std::ifstream input(_path, std::ios::binary);
        if (!input)
        {
            return false;
        }
        std::ostringstream stream;
        stream << input.rdbuf();
        _source = stream.str();
        return true;
    }

    /**
     * @brief HLSLを新規コンパイルします。
     * @param[in] _shaderName シェーダー名です。
     * @param[in] _stage シェーダーステージです。
     * @param[out] _errorMessage エラー文字列の出力先です。
     * @return 成功時はシェーダーです。
     */
    std::shared_ptr<Shader> CompileShader(
        const std::string& _shaderName,
        SHADER_STAGE _stage,
        std::string& _errorMessage)
    {
        const std::filesystem::path relativePath = ShaderLibrary::BuildShaderPath(_shaderName);
        if (relativePath.empty())
        {
            _errorMessage = "Invalid shader name: " + _shaderName;
            return nullptr;
        }
        const std::filesystem::path resolvedPath = DataPathResolver::Resolve(relativePath);
        std::string source;
        if (!ReadSource(resolvedPath, source))
        {
            _errorMessage = "Failed to read shader: " + resolvedPath.string();
            return nullptr;
        }

        std::shared_ptr<Shader> shader;
        if (_stage == SHADER_STAGE::VERTEX)
        {
            shader = std::static_pointer_cast<Shader>(std::make_shared<VertexShader>());
        }
        else
        {
            shader = std::static_pointer_cast<Shader>(std::make_shared<PixelShader>());
        }
        ShaderIncludeHandler includeHandler(
            DataPathResolver::Resolve(std::filesystem::path("Data/Shaders")));
        if (FAILED(shader->Compile(source.c_str(), &includeHandler, &_errorMessage)))
        {
            if (_errorMessage.empty())
            {
                _errorMessage = "Failed to compile shader: " + resolvedPath.string();
            }
            return nullptr;
        }
        return shader;
    }
}

std::filesystem::path ShaderLibrary::BuildShaderPath(const std::string& _shaderName)
{
    if (_shaderName.empty())
    {
        return {};
    }
    std::filesystem::path name(_shaderName);
    if (name.is_absolute())
    {
        return {};
    }
    for (const auto& component : name)
    {
        if (component == "..")
        {
            return {};
        }
    }
    if (name.extension() != ".hlsl")
    {
        name += ".hlsl";
    }
    return std::filesystem::path("Data/Shaders") / name;
}

std::filesystem::path ShaderLibrary::ResolveIncludePath(const std::string& _includeName)
{
    if (_includeName.empty())
    {
        return {};
    }
    const std::filesystem::path name(_includeName);
    if (name.is_absolute())
    {
        return {};
    }
    for (const auto& component : name)
    {
        if (component == "..")
        {
            return {};
        }
    }
    return std::filesystem::path("Data/Shaders") / name;
}

std::shared_ptr<Shader> ShaderLibrary::Load(
    const std::string& _shaderName,
    SHADER_STAGE _stage)
{
    const std::string key = MakeCacheKey(_shaderName, _stage);
    const auto cacheIterator = g_cache.find(key);
    if (cacheIterator != g_cache.end())
    {
        return cacheIterator->second.m_shader;
    }

    std::string errorMessage;
    std::shared_ptr<Shader> shader = CompileShader(_shaderName, _stage, errorMessage);
    if (!shader)
    {
        g_lastError = std::move(errorMessage);
        return nullptr;
    }
    g_cache.emplace(key, CacheEntry{ _shaderName, _stage, shader });
    g_lastError.clear();
    return shader;
}

bool ShaderLibrary::ReloadAll()
{
    std::map<std::string, std::shared_ptr<Shader>> replacements;
    for (const auto& [key, entry] : g_cache)
    {
        std::string errorMessage;
        std::shared_ptr<Shader> shader = CompileShader(entry.m_name, entry.m_stage, errorMessage);
        if (!shader)
        {
            // 全件成功するまでは元のキャッシュを保ち、部分的な差し替えを防ぎます。
            g_lastError = std::move(errorMessage);
            return false;
        }
        replacements.emplace(key, std::move(shader));
    }

    for (auto& [key, shader] : replacements)
    {
        g_cache.at(key).m_shader = std::move(shader);
    }

    g_lastError.clear();
    return true;
}

const std::string& ShaderLibrary::GetLastError()
{
    return g_lastError;
}

void ShaderLibrary::Clear()
{
    g_cache.clear();
    g_lastError.clear();
}
