#include "Logger.hpp"
#include <windows.h>
#include <fstream>
#include <mutex>
#include <chrono>
#include <iostream>

namespace bf1vr {

static std::ofstream g_logFile;
static std::mutex g_logMutex;
static bool g_logInitialized = false;

static void EnsureLogFile() {
    if (g_logInitialized) return;

    wchar_t dllPath[MAX_PATH];
    HMODULE hThis = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&EnsureLogFile, &hThis);
    GetModuleFileNameW(hThis, dllPath, MAX_PATH);

    std::wstring logPath = dllPath;
    size_t lastSlash = logPath.find_last_of(L"\\/");
    if (lastSlash != std::wstring::npos) {
        logPath = logPath.substr(0, lastSlash + 1) + L"dxgi_proxy.log";
    } else {
        logPath = L"dxgi_proxy.log";
    }

    g_logFile.open(logPath, std::ios::out | std::ios::app);
    g_logInitialized = true;
}

void Log(const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    EnsureLogFile();

    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    char timeBuf[32];
    ctime_s(timeBuf, sizeof(timeBuf), &time);
    std::string t(timeBuf);
    if (!t.empty() && t.back() == '\n') t.pop_back();

    if (g_logFile.is_open()) {
        g_logFile << "[" << t << "] " << msg << std::endl;
        g_logFile.flush();
    }
    std::cout << "[" << t << "] " << msg << std::endl;
}

} // namespace bf1vr
