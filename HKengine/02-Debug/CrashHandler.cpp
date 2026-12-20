#include "CrashHandler.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <DbgHelp.h>

#include <cstdlib>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <string>

#include "Logger.h"

#pragma comment(lib, "Dbghelp.lib")

namespace
{
    std::filesystem::path GetCrashDumpPath()
    {
        char modulePath[MAX_PATH]{};
        const DWORD length = GetModuleFileNameA(nullptr, modulePath, ARRAYSIZE(modulePath));
        if (length == 0 || length >= ARRAYSIZE(modulePath))
        {
            return std::filesystem::path("HKCrash.dmp");
        }
        return std::filesystem::path(modulePath).parent_path() / "HKCrash.dmp";
    }

    void WriteMiniDump(EXCEPTION_POINTERS* _exceptionPointers)
    {
        const std::filesystem::path dumpPath = GetCrashDumpPath();
        HANDLE dumpFile = CreateFileA(
            dumpPath.string().c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (dumpFile == INVALID_HANDLE_VALUE)
        {
            return;
        }

        MINIDUMP_EXCEPTION_INFORMATION exceptionInformation{};
        exceptionInformation.ThreadId = GetCurrentThreadId();
        exceptionInformation.ExceptionPointers = _exceptionPointers;
        exceptionInformation.ClientPointers = FALSE;
        const MINIDUMP_TYPE dumpType = static_cast<MINIDUMP_TYPE>(
            MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory);
        // 例外情報がない呼び出しでは、ダンプにも例外情報を渡しません。
        MINIDUMP_EXCEPTION_INFORMATION* dumpExceptionInformation = nullptr;
        if (_exceptionPointers != nullptr)
        {
            dumpExceptionInformation = &exceptionInformation;
        }
        (void)MiniDumpWriteDump(
            GetCurrentProcess(),
            GetCurrentProcessId(),
            dumpFile,
            dumpType,
            dumpExceptionInformation,
            nullptr,
            nullptr);
        CloseHandle(dumpFile);
    }

    LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* _exceptionPointers)
    {
        DWORD code = 0;
        const void* address = nullptr;
        // OSから例外レコードを取得できた場合だけ詳細を参照します。
        if (_exceptionPointers != nullptr && _exceptionPointers->ExceptionRecord != nullptr)
        {
            code = _exceptionPointers->ExceptionRecord->ExceptionCode;
            address = _exceptionPointers->ExceptionRecord->ExceptionAddress;
        }
        Logger::Fatal(
            "[Crash] Unhandled SEH. Code = 0x"
            + std::to_string(code)
            + ", Address = "
            + std::to_string(reinterpret_cast<std::uintptr_t>(address)));
        WriteMiniDump(_exceptionPointers);
        return EXCEPTION_EXECUTE_HANDLER;
    }

    [[noreturn]] void TerminateHandler()
    {
        Logger::Fatal("[Crash] std::terminate invoked.");
        std::abort();
    }
}

void CrashHandler::Install()
{
    SetUnhandledExceptionFilter(OnUnhandledException);
    std::set_terminate(TerminateHandler);
}
