#include "ShaderIncludeHandler.h"

#include <fstream>
#include <limits>
#include <new>
#include <utility>

namespace
{
    /**
     * @brief パスがインクルード元ディレクトリの配下か確認します。
     * @param[in] _rootDirectory 許可するルートです。
     * @param[in] _candidatePath 確認するパスです。
     * @return 配下ならtrueです。
     */
    bool IsWithinRoot(
        const std::filesystem::path& _rootDirectory,
        const std::filesystem::path& _candidatePath)
    {
        const std::filesystem::path normalizedRoot = _rootDirectory.lexically_normal();
        const std::filesystem::path normalizedCandidate = _candidatePath.lexically_normal();

        auto rootIterator = normalizedRoot.begin();
        auto candidateIterator = normalizedCandidate.begin();
        while (rootIterator != normalizedRoot.end())
        {
            if (candidateIterator == normalizedCandidate.end() || *rootIterator != *candidateIterator)
            {
                return false;
            }
            ++rootIterator;
            ++candidateIterator;
        }
        return true;
    }
}

ShaderIncludeHandler::ShaderIncludeHandler(std::filesystem::path _shaderDirectory)
    : m_shaderDirectory(std::move(_shaderDirectory).lexically_normal())
{
}

HRESULT ShaderIncludeHandler::Open(
    D3D_INCLUDE_TYPE,
    LPCSTR _fileName,
    LPCVOID,
    LPCVOID* _data,
    UINT* _bytes)
{
    if (_fileName == nullptr || _data == nullptr || _bytes == nullptr)
    {
        return E_INVALIDARG;
    }

    const std::filesystem::path includePath(_fileName);
    if (includePath.empty() || includePath.is_absolute())
    {
        return E_ACCESSDENIED;
    }
    for (const auto& component : includePath)
    {
        if (component == "..")
        {
            return E_ACCESSDENIED;
        }
    }

    const std::filesystem::path resolvedPath =
        (m_shaderDirectory / includePath).lexically_normal();
    if (!IsWithinRoot(m_shaderDirectory, resolvedPath))
    {
        return E_ACCESSDENIED;
    }

    std::ifstream input(resolvedPath, std::ios::binary | std::ios::ate);
    if (!input)
    {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    const std::streampos size = input.tellg();
    if (size < 0 || static_cast<unsigned long long>(size)
        > 0xffffffffull)
    {
        return E_FAIL;
    }
    input.seekg(0, std::ios::beg);

    const std::size_t byteCount = static_cast<std::size_t>(size);
    // 空のファイルでも、Closeで解放するためのバッファを確保します。
    std::size_t allocationSize = byteCount;
    if (byteCount == 0)
    {
        allocationSize = 1;
    }
    auto* buffer = new (std::nothrow) char[allocationSize];
    if (buffer == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    bool isRead = true;
    if (byteCount > 0)
    {
        isRead = static_cast<bool>(input.read(buffer, static_cast<std::streamsize>(byteCount)));
    }
    if (!isRead)
    {
        delete[] buffer;
        return E_FAIL;
    }

    *_data = buffer;
    *_bytes = static_cast<UINT>(byteCount);
    return S_OK;
}

HRESULT ShaderIncludeHandler::Close(LPCVOID _data)
{
    delete[] static_cast<const char*>(_data);
    return S_OK;
}
