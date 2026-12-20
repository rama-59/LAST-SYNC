#include "Logger.h"

#define WIN32_LEAN_AND_MEAN
#ifdef _WIN32
#include <Windows.h>
#endif

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>

namespace
{
    const char* ToString(LOG_LEVEL _level)
    {
        switch (_level)
        {
        case LOG_LEVEL::INFO: return "Info";
        case LOG_LEVEL::WARNING: return "Warning";
        case LOG_LEVEL::ERROR_VALUE: return "Error";
        case LOG_LEVEL::FATAL: return "Fatal";
        default: return "Unknown";
        }
    }

    std::filesystem::path GetLogPath()
    {
#ifdef _WIN32
        char modulePath[MAX_PATH]{};
        const DWORD length = GetModuleFileNameA(nullptr, modulePath, ARRAYSIZE(modulePath));
        if (length == 0 || length >= ARRAYSIZE(modulePath))
        {
            return std::filesystem::path("HKLog.txt");
        }
        return std::filesystem::path(modulePath).parent_path() / "HKLog.txt";
#else
        return std::filesystem::path("HKLog.txt");
#endif
    }

    std::string MakeLine(LOG_LEVEL _level, const std::string& _message)
    {
        const auto now = std::chrono::system_clock::now();
        const auto time = std::chrono::system_clock::to_time_t(now);
        const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()) % 1000;
        tm localTime{};
#ifdef _WIN32
        localtime_s(&localTime, &time);
#else
        localtime_r(&time, &localTime);
#endif

        std::ostringstream stream;
        stream << '[' << ToString(_level) << "] "
            << std::put_time(&localTime, "%Y-%m-%d %H:%M:%S")
            << '.' << std::setfill('0') << std::setw(3) << milliseconds.count()
            << ' ' << _message << "\r\n";
        return stream.str();
    }
}

void Logger::Info(const std::string& _message)
{
#if defined(_DEBUG) || defined(HK_SERVER_HEADLESS)
    Write(LOG_LEVEL::INFO, _message);
#else
    (void)_message;
#endif
}

void Logger::Warning(const std::string& _message)
{
    Write(LOG_LEVEL::WARNING, _message);
}

void Logger::Error(const std::string& _message)
{
    Write(LOG_LEVEL::ERROR_VALUE, _message);
}

void Logger::Fatal(const std::string& _message)
{
    Write(LOG_LEVEL::FATAL, _message);
}

void Logger::Write(LOG_LEVEL _level, const std::string& _message)
{
    static std::mutex logMutex;
    std::unique_lock<std::mutex> lock(logMutex, std::try_to_lock);
    const std::string line = MakeLine(_level, _message);

#ifdef _WIN32
    OutputDebugStringA(line.c_str());
#endif
#if defined(_DEBUG) || defined(HK_SERVER_HEADLESS)
    if (_level == LOG_LEVEL::ERROR_VALUE || _level == LOG_LEVEL::FATAL)
    {
        std::cerr << line;
    }
    else
    {
        std::cout << line;
    }
    std::cerr.flush();
    std::cout.flush();
#endif

    if (!lock.owns_lock())
    {
        return;
    }
	try
	{
		std::ofstream file(GetLogPath(), std::ios::out | std::ios::app | std::ios::binary);
		if (file)
		{
			file << line;
			file.flush();
		}
	}
	catch (...)
	{
		// ログ出力失敗で本体のエラー処理を止めない。
	}
}

