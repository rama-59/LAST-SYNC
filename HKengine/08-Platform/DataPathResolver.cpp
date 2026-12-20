#include "DataPathResolver.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef _WIN32
#include <Windows.h>
#endif

#include <array>
#include <system_error>

namespace
{
    /**
     * @brief 指定位置から親へ移動しながらソリューションルートを検索します。
     * @param[in] _startPath 検索開始位置です。
     * @return 見つかったルートです。見つからない場合は空パスです。
     */
    std::filesystem::path FindSolutionRoot(std::filesystem::path _startPath)
    {
        std::error_code errorCode;
        for (int depth = 0; depth < 8 && !_startPath.empty(); ++depth)
        {
            bool isProjectRoot = std::filesystem::exists(_startPath / "HKFrameWorkV2.slnx", errorCode);
            if (!isProjectRoot)
            {
                isProjectRoot = std::filesystem::is_directory(_startPath / "Data/Maps", errorCode);
            }
            if (isProjectRoot)
            {
                return _startPath;
            }
            errorCode.clear();

            const std::filesystem::path parentPath = _startPath.parent_path();
            if (parentPath == _startPath)
            {
                break;
            }
            _startPath = parentPath;
        }
        return {};
    }

    /**
     * @brief 現在実行中のexeが置かれたディレクトリを取得します。
     * @return exeのディレクトリです。取得失敗時は空パスです。
     */
    std::filesystem::path GetExecutableDirectory()
    {
#ifdef _WIN32
        std::array<wchar_t, 32768> executablePath{};
        const DWORD length = GetModuleFileNameW(
            nullptr,
            executablePath.data(),
            static_cast<DWORD>(executablePath.size()));
        if (length == 0 || length >= executablePath.size())
        {
            return {};
        }
        return std::filesystem::path(executablePath.data()).parent_path();
#else
        std::error_code errorCode;
        const std::filesystem::path executable = std::filesystem::read_symlink("/proc/self/exe", errorCode);
        if (errorCode)
        {
            return {};
        }
        return executable.parent_path();
#endif
    }
}

std::filesystem::path DataPathResolver::Resolve(const std::filesystem::path& _filePath)
{
    if (_filePath.empty() || _filePath.is_absolute())
    {
        return _filePath;
    }

    const auto firstComponent = _filePath.begin();
    if (firstComponent == _filePath.end() || *firstComponent != "Data")
    {
        return _filePath;
    }

    const std::filesystem::path executableDirectory = GetExecutableDirectory();
    std::error_code dataDirectoryError;
    // 配布フォルダーではexeに同梱されたDataを優先します。個別ファイルが
    // 欠けていても開発用Dataへ混在させず、保存先も配布フォルダー内に揃えます。
    if (!executableDirectory.empty()
        && std::filesystem::is_directory(executableDirectory / "Data", dataDirectoryError))
    {
        return executableDirectory / _filePath;
    }

    std::filesystem::path solutionRoot = FindSolutionRoot(executableDirectory);
    if (solutionRoot.empty())
    {
        std::error_code errorCode;
        solutionRoot = FindSolutionRoot(std::filesystem::current_path(errorCode));
    }

    // ルートが見つからない場合は、呼び出し元の相対パスの意味を保ちます。
    if (solutionRoot.empty())
    {
        return _filePath;
    }
    return solutionRoot / _filePath;
}


