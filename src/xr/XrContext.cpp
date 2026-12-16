#include "XrContext.hpp"
#include "../module/Logger.hpp"
#include "../module/VRConfig.hpp"
#include <tlhelp32.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dxgi.lib")

namespace bf1vr::xr {

namespace {

std::string WideToUtf8(const std::wstring& wstr) {
    if (wstr.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string TrimAscii(std::string s) {
    auto isSpace = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) {
        s.erase(s.begin());
    }
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) {
        s.pop_back();
    }
    return s;
}

bool FileExistsWide(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

std::wstring QueryRegistryStringValue(HKEY root, const wchar_t* subKey, const wchar_t* valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return {};
    }

    DWORD type = 0;
    DWORD byteSize = 0;
    std::wstring result;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &byteSize) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && byteSize >= sizeof(wchar_t))
    {
        std::vector<wchar_t> buf(byteSize / sizeof(wchar_t) + 1, L'\0');
        if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &byteSize) == ERROR_SUCCESS) {
            result = buf.data();
        }
    }
    RegCloseKey(hKey);
    return result;
}

bool IsCurrentProcessHighIntegrity() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return false;
    }

    DWORD len = 0;
    GetTokenInformation(hToken, TokenIntegrityLevel, nullptr, 0, &len);
    if (len == 0) {
        CloseHandle(hToken);
        return false;
    }

    std::vector<uint8_t> buf(len);
    bool isHigh = false;
    auto* til = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf.data());
    if (GetTokenInformation(hToken, TokenIntegrityLevel, til, len, &len)) {
        PUCHAR countPtr = GetSidSubAuthorityCount(til->Label.Sid);
        if (countPtr && *countPtr > 0) {
            DWORD rid = *GetSidSubAuthority(til->Label.Sid, static_cast<DWORD>(*countPtr - 1));
            isHigh = (rid >= SECURITY_MANDATORY_HIGH_RID);
        }
    }
    CloseHandle(hToken);
    return isHigh;
}

ActiveCompositorSnapshot SnapshotActiveCompositors() {
    ActiveCompositorSnapshot snap{};
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return snap;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"VirtualDesktop.Streamer.exe") == 0) {
                snap.virtualDesktopRunning = true;
            } else if (_wcsicmp(pe.szExeFile, L"vrserver.exe") == 0 ||
                       _wcsicmp(pe.szExeFile, L"vrcompositor.exe") == 0)
            {
                snap.steamVrRunning = true;
            } else if (_wcsicmp(pe.szExeFile, L"OculusDash.exe") == 0 ||
                       _wcsicmp(pe.szExeFile, L"OVRServer_x64.exe") == 0)
            {
                snap.oculusRunning = true;
            } else if (_wcsicmp(pe.szExeFile, L"PICO Connect.exe") == 0 ||
                       _wcsicmp(pe.szExeFile, L"PICOConnectService.exe") == 0 ||
                       _wcsicmp(pe.szExeFile, L"PicoStreamingAssistant.exe") == 0 ||
                       _wcsicmp(pe.szExeFile, L"StreamingAssistant.exe") == 0)
            {
                snap.picoConnectRunning = true;
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return snap;
}

std::wstring QueryRegistryActiveRuntime() {
    return QueryRegistryStringValue(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime");
}

std::wstring GetEnvVarWide(const wchar_t* name) {
    DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (len <= 1) return {};
    std::wstring val(len - 1, L'\0');
    GetEnvironmentVariableW(name, val.data(), len);
    return val;
}

std::wstring NormalizeSlashesWide(std::wstring p) {
    for (wchar_t& ch : p) {
        if (ch == L'/') ch = L'\\';
    }
    return p;
}

std::vector<std::wstring> ParseSteamLibraryFoldersVdf(const std::wstring& vdfPath) {
    std::vector<std::wstring> roots;
    if (!FileExistsWide(vdfPath)) return roots;

    std::ifstream ifs(vdfPath, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return roots;

    std::string line;
    while (std::getline(ifs, line)) {
        const std::string lower = ToLowerAscii(line);
        const size_t keyPos = lower.find("\"path\"");
        if (keyPos == std::string::npos) continue;

        const size_t firstQuote = line.find('"', keyPos + 6);
        if (firstQuote == std::string::npos) continue;

        std::string rawPath;
        for (size_t i = firstQuote + 1; i < line.size(); ++i) {
            if (line[i] == '\\' && i + 1 < line.size() && (line[i + 1] == '\\' || line[i + 1] == '"')) {
                rawPath.push_back(line[i + 1]);
                ++i;
            } else if (line[i] == '"') {
                break;
            } else {
                rawPath.push_back(line[i]);
            }
        }
        if (!rawPath.empty()) {
            roots.push_back(NormalizeSlashesWide(Utf8ToWide(rawPath)));
        }
    }
    return roots;
}

std::wstring FindRuntimeManifestInRegistry(OpenXrRuntimeKind kind) {
    if (kind == OpenXrRuntimeKind::Unknown) return {};

    // 1. Check ActiveRuntime first if it matches the requested kind
    const std::wstring active = QueryRegistryActiveRuntime();
    if (!active.empty() &&
        ClassifyOpenXrRuntimePath(WideToUtf8(active)) == kind &&
        FileExistsWide(active))
    {
        return active;
    }

    // 2. Scan HKLM\SOFTWARE\Khronos\OpenXR\1\AvailableRuntimes (prefer enabled REG_DWORD == 0)
    std::wstring fallbackExisting;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1\\AvailableRuntimes", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        for (DWORD idx = 0;; ++idx) {
            wchar_t valueName[1024]{};
            DWORD valueNameChars = static_cast<DWORD>(std::size(valueName));
            DWORD type = 0;
            DWORD data = 0;
            DWORD dataSize = sizeof(data);
            LONG rc = RegEnumValueW(hKey, idx, valueName, &valueNameChars, nullptr, &type, reinterpret_cast<LPBYTE>(&data), &dataSize);
            if (rc != ERROR_SUCCESS) break;

            std::wstring candidate(valueName, valueNameChars);
            if (ClassifyOpenXrRuntimePath(WideToUtf8(candidate)) == kind && FileExistsWide(candidate)) {
                if (type == REG_DWORD && data == 0) {
                    RegCloseKey(hKey);
                    return candidate;
                }
                if (fallbackExisting.empty()) {
                    fallbackExisting = candidate;
                }
            }
        }
        RegCloseKey(hKey);
    }

    return fallbackExisting;
}

std::wstring FindSteamXrManifestPath() {
    if (const std::wstring regFound = FindRuntimeManifestInRegistry(OpenXrRuntimeKind::SteamVR); !regFound.empty()) {
        return regFound;
    }

    std::vector<std::wstring> steamRoots;
    const std::wstring steamPath = NormalizeSlashesWide(
        QueryRegistryStringValue(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"));
    if (!steamPath.empty()) {
        steamRoots.push_back(steamPath);
        auto vdfLibs = ParseSteamLibraryFoldersVdf(steamPath + L"\\steamapps\\libraryfolders.vdf");
        steamRoots.insert(steamRoots.end(), vdfLibs.begin(), vdfLibs.end());
    }

    const std::wstring progFilesX86 = GetEnvVarWide(L"ProgramFiles(x86)");
    if (!progFilesX86.empty()) {
        const std::wstring defRoot = progFilesX86 + L"\\Steam";
        steamRoots.push_back(defRoot);
        auto vdfLibs = ParseSteamLibraryFoldersVdf(defRoot + L"\\steamapps\\libraryfolders.vdf");
        steamRoots.insert(steamRoots.end(), vdfLibs.begin(), vdfLibs.end());
    }
    steamRoots.push_back(L"C:\\Program Files (x86)\\Steam");
    steamRoots.push_back(L"C:\\Program Files\\Steam");

    for (const auto& root : steamRoots) {
        if (root.empty()) continue;
        const std::wstring candidate = root + L"\\steamapps\\common\\SteamVR\\steamxr_win64.json";
        if (FileExistsWide(candidate)) {
            return candidate;
        }
    }
    return {};
}

std::wstring FindRuntimeManifestPath(OpenXrRuntimeKind kind) {
    if (kind == OpenXrRuntimeKind::Unknown) return {};
    if (kind == OpenXrRuntimeKind::SteamVR) {
        return FindSteamXrManifestPath();
    }

    if (const std::wstring regFound = FindRuntimeManifestInRegistry(kind); !regFound.empty()) {
        return regFound;
    }

    const std::wstring progFiles = GetEnvVarWide(L"ProgramFiles");
    std::vector<std::wstring> candidates;

    switch (kind) {
    case OpenXrRuntimeKind::VDXR: {
        const std::wstring vdReg = QueryRegistryStringValue(
            HKEY_LOCAL_MACHINE, L"SOFTWARE\\Virtual Desktop, Inc.\\Virtual Desktop Streamer", L"InstallPath");
        if (!vdReg.empty()) {
            candidates.push_back(NormalizeSlashesWide(vdReg) + L"\\OpenXR\\virtualdesktop-openxr.json");
            candidates.push_back(NormalizeSlashesWide(vdReg) + L"\\virtualdesktop-openxr.json");
        }
        if (!progFiles.empty()) {
            candidates.push_back(progFiles + L"\\Virtual Desktop Streamer\\OpenXR\\virtualdesktop-openxr.json");
            candidates.push_back(progFiles + L"\\Virtual Desktop Streamer\\virtualdesktop-openxr.json");
        }
        candidates.push_back(L"C:\\Program Files\\Virtual Desktop Streamer\\OpenXR\\virtualdesktop-openxr.json");
        candidates.push_back(L"C:\\Program Files\\Virtual Desktop Streamer\\virtualdesktop-openxr.json");
        break;
    }
    case OpenXrRuntimeKind::Oculus: {
        const std::wstring oculusBaseWow = QueryRegistryStringValue(
            HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Oculus VR, LLC\\Oculus", L"Base");
        if (!oculusBaseWow.empty()) {
            candidates.push_back(NormalizeSlashesWide(oculusBaseWow) + L"Support\\oculus-runtime\\oculus_openxr_64.json");
            candidates.push_back(NormalizeSlashesWide(oculusBaseWow) + L"\\Support\\oculus-runtime\\oculus_openxr_64.json");
        }
        const std::wstring oculusBase = QueryRegistryStringValue(
            HKEY_LOCAL_MACHINE, L"SOFTWARE\\Oculus VR, LLC\\Oculus", L"Base");
        if (!oculusBase.empty()) {
            candidates.push_back(NormalizeSlashesWide(oculusBase) + L"Support\\oculus-runtime\\oculus_openxr_64.json");
            candidates.push_back(NormalizeSlashesWide(oculusBase) + L"\\Support\\oculus-runtime\\oculus_openxr_64.json");
        }
        if (!progFiles.empty()) {
            candidates.push_back(progFiles + L"\\Oculus\\Support\\oculus-runtime\\oculus_openxr_64.json");
            candidates.push_back(progFiles + L"\\Meta Horizon\\Support\\oculus-runtime\\oculus_openxr_64.json");
        }
        candidates.push_back(L"C:\\Program Files\\Oculus\\Support\\oculus-runtime\\oculus_openxr_64.json");
        candidates.push_back(L"C:\\Program Files\\Meta Horizon\\Support\\oculus-runtime\\oculus_openxr_64.json");
        break;
    }
    case OpenXrRuntimeKind::Pico: {
        if (!progFiles.empty()) {
            candidates.push_back(progFiles + L"\\PICO Connect\\openxr\\picostreaming-openxr.json");
            candidates.push_back(progFiles + L"\\PICO Connect\\picostreaming-openxr.json");
            candidates.push_back(progFiles + L"\\PICO Connect TMP\\openxr\\picostreaming-openxr.json");
            candidates.push_back(progFiles + L"\\PICO Connect TMP\\picostreaming-openxr.json");
            candidates.push_back(progFiles + L"\\PICO\\PICO Connect\\openxr\\picostreaming-openxr.json");
        }
        candidates.push_back(L"C:\\Program Files\\PICO Connect\\openxr\\picostreaming-openxr.json");
        candidates.push_back(L"C:\\Program Files\\PICO Connect\\picostreaming-openxr.json");
        candidates.push_back(L"C:\\Program Files\\PICO Connect TMP\\openxr\\picostreaming-openxr.json");
        candidates.push_back(L"C:\\Program Files\\PICO Connect TMP\\picostreaming-openxr.json");
        candidates.push_back(L"C:\\Program Files\\Streaming Assistant\\openxr\\picostreaming-openxr.json");
        break;
    }
    default:
        break;
    }

    for (const auto& candidate : candidates) {
        if (FileExistsWide(candidate)) {
            return candidate;
        }
    }
    return {};
}

bool DirectoryExistsWide(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

std::wstring ParentDirWide(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? std::wstring{} : path.substr(0, pos);
}

void DisarmEaIgoSharedMemoryBeforeXrSpawn() noexcept {
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, "IGOSharedMemFileMap");
    if (!hMap) return;
    if (void* view = MapViewOfFile(hMap, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 4)) {
        auto* flags = static_cast<volatile uint8_t*>(view);
        flags[0] = 0;
        flags[1] = 0;
        flags[2] = 0;
        flags[3] = 0;
        MemoryBarrier();
        UnmapViewOfFile(view);
    }
    CloseHandle(hMap);
}

bool RunVrPathRegCommand(const std::wstring& vrpathRegExe, const std::wstring& args) {
    std::wstring cmdLine = L"\"" + vrpathRegExe + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(vrpathRegExe.c_str(), cmdLine.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        return false;
    }
    WaitForSingleObject(pi.hProcess, 4000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exitCode == 0;
}

// 守护 %LOCALAPPDATA%\openvr\openvrpaths.vrpath：若因磁盘写满等故障被截断为 0 字节或丢失 "runtime" 字段，
// SteamVR vrclient_x64.dll 会在 OpenXR Loader 协商阶段直接报 error -2 / XR_ERROR_RUNTIME_UNAVAILABLE (-51)。
// 此处在加载运行时前只读校验，发现损坏时自动通过 vrpathreg.exe 无窗重建核心路径与常见串流外部驱动。
void EnsureOpenVrPathRegistryHealthy() {
    const std::wstring localAppData = GetEnvVarWide(L"LOCALAPPDATA");
    if (localAppData.empty()) return;

    const std::wstring vrpathFile = localAppData + L"\\openvr\\openvrpaths.vrpath";
    bool needsRepair = false;

    if (FileExistsWide(vrpathFile)) {
        std::ifstream ifs(vrpathFile, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        if (content.size() < 16 || content.find("\"runtime\"") == std::string::npos) {
            needsRepair = true;
            bf1vr::Log("[OpenXR WARNING] Detected corrupted/truncated openvrpaths.vrpath (" +
                       std::to_string(content.size()) + " bytes): " + WideToUtf8(vrpathFile));
        }
    } else {
        const std::wstring steamXr = FindSteamXrManifestPath();
        if (!steamXr.empty()) {
            needsRepair = true;
            bf1vr::Log("[OpenXR WARNING] openvrpaths.vrpath is missing while SteamVR is installed: " +
                       WideToUtf8(vrpathFile));
        }
    }

    if (!needsRepair) {
        return;
    }

    const std::wstring steamXrJson = FindSteamXrManifestPath();
    if (steamXrJson.empty()) return;

    const std::wstring steamVrRoot = ParentDirWide(steamXrJson);
    const std::wstring vrpathRegExe = steamVrRoot + L"\\bin\\win64\\vrpathreg.exe";
    if (!FileExistsWide(vrpathRegExe)) {
        bf1vr::Log("[OpenXR ERROR] Cannot self-heal openvrpaths.vrpath: vrpathreg.exe not found at " +
                   WideToUtf8(vrpathRegExe));
        return;
    }

    // Derive Steam root (...\Steam\steamapps\common\SteamVR -> ...\Steam)
    const std::wstring commonDir = ParentDirWide(steamVrRoot);
    const std::wstring steamappsDir = ParentDirWide(commonDir);
    const std::wstring steamRoot = ParentDirWide(steamappsDir);

    DeleteFileW(vrpathFile.c_str());
    bool ok = RunVrPathRegCommand(vrpathRegExe, L"setruntime \"" + steamVrRoot + L"\"");
    if (!steamRoot.empty() && DirectoryExistsWide(steamRoot + L"\\config")) {
        RunVrPathRegCommand(vrpathRegExe, L"setconfig \"" + steamRoot + L"\\config\"");
    }
    if (!steamRoot.empty() && DirectoryExistsWide(steamRoot + L"\\logs")) {
        RunVrPathRegCommand(vrpathRegExe, L"setlog \"" + steamRoot + L"\\logs\"");
    }

    const std::wstring appData = GetEnvVarWide(L"APPDATA");
    std::vector<std::wstring> candidateDrivers = {
        L"C:\\Program Files\\PICO Connect TMP\\openvr_driver",
        L"C:\\Program Files\\PICO Connect\\openvr_driver",
        L"C:\\Program Files\\Virtual Desktop Streamer\\OpenVRDriver"
    };
    if (!appData.empty()) {
        candidateDrivers.push_back(appData + L"\\PaperTracker\\PaperTracker\\steamvr_driver");
    }
    for (const auto& drv : candidateDrivers) {
        if (DirectoryExistsWide(drv)) {
            RunVrPathRegCommand(vrpathRegExe, L"adddriver \"" + drv + L"\"");
        }
    }

    bf1vr::Log(std::string("[OpenXR] Self-heal of openvrpaths.vrpath ") +
               (ok ? "succeeded via vrpathreg.exe." : "attempted (check vrpathreg output)."));
}

struct InitialRuntimePreflight {
    OpenXrRuntimeKind attemptedKind = OpenXrRuntimeKind::Unknown;
    ActiveCompositorSnapshot compositors{};
    bool highIntegrity = false;
    bool hasExternalUserEnv = false;
};

static bool g_autoOverrodeRuntimeEnv = false;

// 智能多运行时路由：
// 1) 若 bf1vr.ini [OpenXR] openxrRuntime 显式指定了 vdxr/steamvr/oculus/pico，则定位对应清单并设置进程级 XR_RUNTIME_JSON；
// 2) 若为 auto（默认），严格尊重系统注册表 ActiveRuntime（VDXR / Meta Quest Link / WMR / SteamVR 绝不因后台残留 vrserver.exe 被篡改）；
// 3) 仅当 ActiveRuntime 指向 PICO Connect 且 SteamVR (vrserver/vrcompositor) 正在活跃运行时，才自动纠偏路由至 steamxr_win64.json。
InitialRuntimePreflight ConfigureRuntimeSelectionForActiveCompositor() {
    InitialRuntimePreflight result{};

    DisarmEaIgoSharedMemoryBeforeXrSpawn();

    VRConfig cfg{};
    cfg.LoadFromFile(VRConfig::GetDefaultIniPath(), false);

    const std::wstring currentEnv = GetEnvVarWide(L"XR_RUNTIME_JSON");
    result.hasExternalUserEnv = (!currentEnv.empty() && !g_autoOverrodeRuntimeEnv);

    const std::wstring activeRuntime = QueryRegistryActiveRuntime();
    const std::string activeRuntimeUtf8 = WideToUtf8(activeRuntime);
    const OpenXrRuntimeKind activeKind = ClassifyOpenXrRuntimePath(activeRuntimeUtf8);
    result.compositors = SnapshotActiveCompositors();
    result.highIntegrity = IsCurrentProcessHighIntegrity();

    bf1vr::Log(std::string("[OpenXR] Runtime preflight: config.openxrRuntime='") + cfg.openxrRuntime +
               "', ActiveRuntime='" + (activeRuntimeUtf8.empty() ? "<unset>" : activeRuntimeUtf8) +
               "' (" + OpenXrRuntimeKindToString(activeKind) +
               "), Compositors[VD=" + (result.compositors.virtualDesktopRunning ? "1" : "0") +
               " SteamVR=" + (result.compositors.steamVrRunning ? "1" : "0") +
               " Oculus=" + (result.compositors.oculusRunning ? "1" : "0") +
               " PICO=" + (result.compositors.picoConnectRunning ? "1" : "0") +
               "], HighIntegrity=" + (result.highIntegrity ? "1" : "0"));

    const RuntimeRoutingDecision decision = DecideInitialRuntimeRouting(
        cfg.openxrRuntime,
        activeRuntimeUtf8,
        result.compositors,
        result.hasExternalUserEnv);

    if (decision.targetRuntime == OpenXrRuntimeKind::SteamVR ||
        (!decision.shouldSetEnv && activeKind == OpenXrRuntimeKind::SteamVR))
    {
        EnsureOpenVrPathRegistryHealthy();
    }

    if (decision.shouldSetEnv) {
        const std::wstring manifestPath = FindRuntimeManifestPath(decision.targetRuntime);
        if (!manifestPath.empty()) {
            SetEnvironmentVariableW(L"XR_RUNTIME_JSON", manifestPath.c_str());
            g_autoOverrodeRuntimeEnv = true;
            result.attemptedKind = decision.targetRuntime;
            bf1vr::Log(std::string("[OpenXR] Routing XR_RUNTIME_JSON -> ") + WideToUtf8(manifestPath) +
                       " (" + OpenXrRuntimeKindToString(decision.targetRuntime) + ": " + decision.reason + ")");
            if (result.highIntegrity) {
                bf1vr::Log("[OpenXR WARNING] Process is running Elevated (High Integrity): Khronos OpenXR Loader "
                           "ignores XR_RUNTIME_JSON in elevated processes. Please set your target runtime as Default "
                           "OpenXR Runtime or run BF1 without Administrator elevation.");
            }
        } else {
            result.attemptedKind = activeKind;
            bf1vr::Log(std::string("[OpenXR WARNING] Requested OpenXR runtime '") +
                       OpenXrRuntimeKindToString(decision.targetRuntime) +
                       "' manifest JSON was not found on disk; falling back to system ActiveRuntime.");
        }
    } else {
        if (result.hasExternalUserEnv) {
            result.attemptedKind = ClassifyOpenXrRuntimePath(WideToUtf8(currentEnv));
            bf1vr::Log("[OpenXR] Respecting user-defined XR_RUNTIME_JSON: " + WideToUtf8(currentEnv));
        } else {
            if (g_autoOverrodeRuntimeEnv) {
                SetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr);
                g_autoOverrodeRuntimeEnv = false;
            }
            result.attemptedKind = activeKind;
            bf1vr::Log(std::string("[OpenXR] ") + decision.reason +
                       " (" + OpenXrRuntimeKindToString(activeKind) + ").");
        }
    }

    return result;
}

struct DxgiAdapterInfo {
    std::string description;
    LUID luid{};
    uint64_t dedicatedVramMB = 0;
    bool isSoftware = false;
};

std::vector<DxgiAdapterInfo> EnumerateDxgiAdapters() {
    std::vector<DxgiAdapterInfo> list;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return list;
    }

    for (UINT idx = 0;; ++idx) {
        ComPtr<IDXGIAdapter1> adapter1;
        if (factory->EnumAdapters1(idx, &adapter1) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (!adapter1) continue;

        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter1->GetDesc1(&desc))) {
            DxgiAdapterInfo info{};
            info.description = WideToUtf8(desc.Description);
            info.luid = desc.AdapterLuid;
            info.dedicatedVramMB = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ull * 1024ull);
            info.isSoftware = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
            list.push_back(std::move(info));
        }
    }
    return list;
}

bool LuidEquals(const LUID& a, const LUID& b) noexcept {
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

bool LuidIsZero(const LUID& luid) noexcept {
    return luid.LowPart == 0 && luid.HighPart == 0;
}

const DxgiAdapterInfo* FindAdapterByLuid(const std::vector<DxgiAdapterInfo>& adapters, const LUID& luid) {
    for (const auto& a : adapters) {
        if (LuidEquals(a.luid, luid)) {
            return &a;
        }
    }
    return nullptr;
}

} // namespace

const char* OpenXrRuntimeKindToString(OpenXrRuntimeKind kind) noexcept {
    switch (kind) {
    case OpenXrRuntimeKind::VDXR:    return "VDXR";
    case OpenXrRuntimeKind::SteamVR: return "SteamVR";
    case OpenXrRuntimeKind::Oculus:  return "Oculus";
    case OpenXrRuntimeKind::Pico:    return "PICO Connect";
    case OpenXrRuntimeKind::WMR:     return "WMR";
    case OpenXrRuntimeKind::Unknown:
    default:                         return "Unknown";
    }
}

OpenXrRuntimeKind ClassifyOpenXrRuntimePath(const std::string& runtimePathUtf8) {
    const std::string lower = ToLowerAscii(runtimePathUtf8);
    if (lower.empty()) {
        return OpenXrRuntimeKind::Unknown;
    }
    if (lower.find("virtualdesktop-openxr") != std::string::npos ||
        lower.find("virtualdesktop") != std::string::npos ||
        lower.find("vdxr") != std::string::npos)
    {
        return OpenXrRuntimeKind::VDXR;
    }
    if (lower.find("steamxr_win64") != std::string::npos ||
        lower.find("steamvr") != std::string::npos)
    {
        return OpenXrRuntimeKind::SteamVR;
    }
    if (lower.find("oculus_openxr") != std::string::npos ||
        lower.find("oculus") != std::string::npos ||
        lower.find("meta horizon") != std::string::npos)
    {
        return OpenXrRuntimeKind::Oculus;
    }
    if (lower.find("picostreaming-openxr") != std::string::npos ||
        lower.find("pico_openxr") != std::string::npos ||
        lower.find("pico") != std::string::npos)
    {
        return OpenXrRuntimeKind::Pico;
    }
    if (lower.find("mixedrealityruntime") != std::string::npos ||
        lower.find("windows.mixedreality") != std::string::npos ||
        lower.find("wmr") != std::string::npos)
    {
        return OpenXrRuntimeKind::WMR;
    }
    return OpenXrRuntimeKind::Unknown;
}

OpenXrRuntimeKind ParseOpenXrRuntimeConfig(const std::string& configValue) {
    const std::string lower = ToLowerAscii(TrimAscii(configValue));
    if (lower == "vdxr")    return OpenXrRuntimeKind::VDXR;
    if (lower == "steamvr") return OpenXrRuntimeKind::SteamVR;
    if (lower == "oculus")  return OpenXrRuntimeKind::Oculus;
    if (lower == "pico")    return OpenXrRuntimeKind::Pico;
    return OpenXrRuntimeKind::Unknown; // "auto" or invalid -> auto
}

RuntimeRoutingDecision DecideInitialRuntimeRouting(
    const std::string& configOpenXrRuntime,
    const std::string& registryActiveRuntimePath,
    const ActiveCompositorSnapshot& compositors,
    bool hasUserEnvOverride)
{
    RuntimeRoutingDecision decision{};
    const OpenXrRuntimeKind explicitKind = ParseOpenXrRuntimeConfig(configOpenXrRuntime);

    if (explicitKind != OpenXrRuntimeKind::Unknown) {
        decision.shouldSetEnv = true;
        decision.targetRuntime = explicitKind;
        decision.reason = std::string("Explicit bf1vr.ini [OpenXR] openxrRuntime=") +
                          ToLowerAscii(TrimAscii(configOpenXrRuntime));
        return decision;
    }

    if (hasUserEnvOverride) {
        decision.shouldSetEnv = false;
        decision.targetRuntime = OpenXrRuntimeKind::Unknown;
        decision.reason = "Respecting external user-defined XR_RUNTIME_JSON";
        return decision;
    }

    const OpenXrRuntimeKind activeKind = ClassifyOpenXrRuntimePath(registryActiveRuntimePath);

    // Narrow auto-override rule: ONLY reroute to SteamVR when registry ActiveRuntime points to
    // PICO Connect AND SteamVR (vrserver/vrcompositor) is actively running.
    // NEVER override VDXR, Meta Quest Link (Oculus), WMR, or SteamVR just because vrserver.exe is lingering!
    if (activeKind == OpenXrRuntimeKind::Pico && compositors.steamVrRunning) {
        decision.shouldSetEnv = true;
        decision.targetRuntime = OpenXrRuntimeKind::SteamVR;
        decision.reason = "PICO Connect ActiveRuntime with active SteamVR compositor detected; "
                          "auto-routing to SteamVR OpenXR to prevent stream hijack";
        return decision;
    }

    decision.shouldSetEnv = false;
    decision.targetRuntime = activeKind;
    decision.reason = "Respecting system registry ActiveRuntime";
    return decision;
}

std::vector<OpenXrRuntimeKind> BuildFallbackRuntimeCandidates(
    OpenXrRuntimeKind failedRuntime,
    const ActiveCompositorSnapshot& compositors)
{
    std::vector<OpenXrRuntimeKind> candidates;
    auto PushIfEligible = [&](bool running, OpenXrRuntimeKind kind) {
        if (!running || kind == failedRuntime) return;
        if (std::find(candidates.begin(), candidates.end(), kind) == candidates.end()) {
            candidates.push_back(kind);
        }
    };

    // Priority order: Virtual Desktop -> SteamVR -> Oculus/Meta Link -> PICO Connect
    PushIfEligible(compositors.virtualDesktopRunning, OpenXrRuntimeKind::VDXR);
    PushIfEligible(compositors.steamVrRunning,        OpenXrRuntimeKind::SteamVR);
    PushIfEligible(compositors.oculusRunning,         OpenXrRuntimeKind::Oculus);
    PushIfEligible(compositors.picoConnectRunning,    OpenXrRuntimeKind::Pico);
    return candidates;
}

bool ShouldRetryWithFallbackRuntime(XrResult failureResult) noexcept {
    return failureResult == XR_ERROR_FORM_FACTOR_UNAVAILABLE || // -35
           failureResult == XR_ERROR_RUNTIME_FAILURE ||         // -2
           failureResult == XR_ERROR_RUNTIME_UNAVAILABLE;       // -51
}

#define XR_CHECK(cmd) \
    do { \
        XrResult res = (cmd); \
        if (XR_FAILED(res)) { \
            bf1vr::Log(std::string("[OpenXR ERROR] " #cmd " failed with code: ") + std::to_string(res)); \
            return false; \
        } \
    } while (0)

XrContext::XrContext() = default;

XrContext::~XrContext() {
    Shutdown();
}

bool XrContext::CheckExtensionSupported(const char* extensionName, XrResult* outLastError) {
    if (outLastError) *outLastError = XR_SUCCESS;
    uint32_t extensionCount = 0;
    XrResult res = xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr);
    if (XR_FAILED(res)) {
        if (outLastError) *outLastError = res;
        bf1vr::Log(std::string("[OpenXR ERROR] xrEnumerateInstanceExtensionProperties(count) failed with code: ") +
                   std::to_string(res));
        return false;
    }
    if (extensionCount == 0) {
        return false;
    }
    std::vector<XrExtensionProperties> extensions(extensionCount, { XR_TYPE_EXTENSION_PROPERTIES });
    res = xrEnumerateInstanceExtensionProperties(nullptr, extensionCount, &extensionCount, extensions.data());
    if (XR_FAILED(res)) {
        if (outLastError) *outLastError = res;
        bf1vr::Log(std::string("[OpenXR ERROR] xrEnumerateInstanceExtensionProperties(list) failed with code: ") +
                   std::to_string(res));
        return false;
    }

    for (const auto& ext : extensions) {
        if (std::strcmp(ext.extensionName, extensionName) == 0) {
            return true;
        }
    }
    return false;
}

bool XrContext::TryInitializeInstanceAndSystemOnce(XrResult& outFailureResult) {
    outFailureResult = XR_SUCCESS;

    // 检查是否支持 XR_KHR_D3D11_enable 扩展
    XrResult extErr = XR_SUCCESS;
    if (!CheckExtensionSupported(XR_KHR_D3D11_ENABLE_EXTENSION_NAME, &extErr)) {
        outFailureResult = XR_FAILED(extErr) ? extErr : XR_ERROR_EXTENSION_NOT_PRESENT;
        bf1vr::Log(std::string("[OpenXR ERROR] Runtime does not support ") + XR_KHR_D3D11_ENABLE_EXTENSION_NAME +
                   " (code=" + std::to_string(outFailureResult) + ")");
        return false;
    }

    std::vector<const char*> enabledExtensions = {
        XR_KHR_D3D11_ENABLE_EXTENSION_NAME
    };

    // 枚举并按运行时支持情况启用可选手柄交互扩展 (PICO / HP Reverb G2 / HTC Vive Cosmos & Focus 3)
    const char* optionalControllerExtensions[] = {
        XR_BD_CONTROLLER_INTERACTION_EXTENSION_NAME,
        XR_EXT_HP_MIXED_REALITY_CONTROLLER_EXTENSION_NAME,
        XR_HTC_VIVE_COSMOS_CONTROLLER_INTERACTION_EXTENSION_NAME,
        XR_HTC_VIVE_FOCUS3_CONTROLLER_INTERACTION_EXTENSION_NAME
    };
    for (const char* extName : optionalControllerExtensions) {
        if (CheckExtensionSupported(extName)) {
            enabledExtensions.push_back(extName);
            bf1vr::Log(std::string("[OpenXR] Optional controller extension supported & enabled: ") + extName);
        } else {
            bf1vr::Log(std::string("[OpenXR] Optional controller extension not offered by runtime: ") + extName);
        }
    }

    m_enabledExtensions.clear();
    m_enabledExtensions.reserve(enabledExtensions.size());
    for (const char* extName : enabledExtensions) {
        m_enabledExtensions.emplace_back(extName);
    }

    XrInstanceCreateInfo createInfo{ XR_TYPE_INSTANCE_CREATE_INFO };
    std::strncpy(createInfo.applicationInfo.applicationName, "BF1VR", XR_MAX_APPLICATION_NAME_SIZE);
    createInfo.applicationInfo.applicationVersion = 1;
    std::strncpy(createInfo.applicationInfo.engineName, "BF1VR_Engine", XR_MAX_ENGINE_NAME_SIZE);
    createInfo.applicationInfo.engineVersion = 1;
    createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExtensions.size());
    createInfo.enabledExtensionNames = enabledExtensions.data();

    XrResult res = xrCreateInstance(&createInfo, &m_instance);
    if (XR_FAILED(res)) {
        outFailureResult = res;
        bf1vr::Log(std::string("[OpenXR ERROR] xrCreateInstance failed with code: ") + std::to_string(res));
        return false;
    }

    XrInstanceProperties instanceProps{ XR_TYPE_INSTANCE_PROPERTIES };
    if (XR_SUCCEEDED(xrGetInstanceProperties(m_instance, &instanceProps))) {
        m_runtimeName = instanceProps.runtimeName;
        std::ostringstream oss;
        oss << "[OpenXR] XrInstance created. Loaded Runtime: '" << instanceProps.runtimeName
            << "' (v" << XR_VERSION_MAJOR(instanceProps.runtimeVersion) << "."
            << XR_VERSION_MINOR(instanceProps.runtimeVersion) << "."
            << XR_VERSION_PATCH(instanceProps.runtimeVersion) << ")";
        bf1vr::Log(oss.str());
    } else {
        m_runtimeName.clear();
        bf1vr::Log("[OpenXR] XrInstance created successfully.");
    }

    // 获取 System
    XrSystemGetInfo systemGetInfo{ XR_TYPE_SYSTEM_GET_INFO };
    systemGetInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    res = xrGetSystem(m_instance, &systemGetInfo, &m_systemId);
    if (XR_FAILED(res)) {
        outFailureResult = res;
        bf1vr::Log(std::string("[OpenXR ERROR] xrGetSystem failed with code: ") + std::to_string(res));
        return false;
    }

    XrSystemProperties systemProps{ XR_TYPE_SYSTEM_PROPERTIES };
    XR_CHECK(xrGetSystemProperties(m_instance, m_systemId, &systemProps));
    bf1vr::Log(std::string("[OpenXR] Headset System Name: ") + systemProps.systemName + ", VendorId: " + std::to_string(systemProps.vendorId));

    // 获取 D3D11 图形要求扩展函数
    XR_CHECK(xrGetInstanceProcAddr(
        m_instance,
        "xrGetD3D11GraphicsRequirementsKHR",
        reinterpret_cast<PFN_xrVoidFunction*>(&m_pfnGetD3D11GraphicsRequirementsKHR)
    ));

    XR_CHECK(m_pfnGetD3D11GraphicsRequirementsKHR(m_instance, m_systemId, &m_graphicsRequirements));
    bf1vr::Log("[OpenXR] Graphics requirements queried successfully.");

    // 检查视图配置
    uint32_t viewConfigCount = 0;
    XR_CHECK(xrEnumerateViewConfigurations(m_instance, m_systemId, 0, &viewConfigCount, nullptr));
    std::vector<XrViewConfigurationType> viewConfigs(viewConfigCount);
    XR_CHECK(xrEnumerateViewConfigurations(m_instance, m_systemId, viewConfigCount, &viewConfigCount, viewConfigs.data()));

    bool stereoSupported = false;
    for (auto config : viewConfigs) {
        if (config == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
            stereoSupported = true;
            break;
        }
    }

    if (!stereoSupported) {
        bf1vr::Log("[OpenXR ERROR] PRIMARY_STEREO view configuration is not supported.");
        return false;
    }

    uint32_t viewCount = 0;
    XR_CHECK(xrEnumerateViewConfigurationViews(m_instance, m_systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount, nullptr));
    m_viewConfigViews.resize(viewCount, { XR_TYPE_VIEW_CONFIGURATION_VIEW });
    XR_CHECK(xrEnumerateViewConfigurationViews(m_instance, m_systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, viewCount, &viewCount, m_viewConfigViews.data()));

    for (uint32_t i = 0; i < viewCount; ++i) {
        bf1vr::Log(std::string("[OpenXR] Eye ") + std::to_string(i) + " resolution: " +
                   std::to_string(m_viewConfigViews[i].recommendedImageRectWidth) + "x" +
                   std::to_string(m_viewConfigViews[i].recommendedImageRectHeight));
    }

    return true;
}

bool XrContext::InitializeInstanceAndSystem() {
    // 必须在任何 xr* 函数触发 Khronos OpenXR Loader 加载运行时 DLL 之前完成当前活跃合成器路由
    const InitialRuntimePreflight preflight = ConfigureRuntimeSelectionForActiveCompositor();

    XrResult firstFailure = XR_SUCCESS;
    if (TryInitializeInstanceAndSystemOnce(firstFailure)) {
        return true;
    }

    // 清理可能已部分创建的 XrInstance，确保 Khronos OpenXR Loader 卸载旧运行时后再按需重连
    OpenXrRuntimeKind failedKind = preflight.attemptedKind;
    if (failedKind == OpenXrRuntimeKind::Unknown && !m_runtimeName.empty()) {
        failedKind = ClassifyOpenXrRuntimePath(m_runtimeName);
    }
    Shutdown();

    if (!ShouldRetryWithFallbackRuntime(firstFailure)) {
        return false;
    }

    const ActiveCompositorSnapshot liveCompositors = SnapshotActiveCompositors();
    const std::vector<OpenXrRuntimeKind> fallbackCandidates =
        BuildFallbackRuntimeCandidates(failedKind, liveCompositors);

    for (OpenXrRuntimeKind cand : fallbackCandidates) {
        const std::wstring manifestPath = FindRuntimeManifestPath(cand);
        if (manifestPath.empty()) {
            bf1vr::Log(std::string("[OpenXR] Fallback candidate ") + OpenXrRuntimeKindToString(cand) +
                       " is running, but its OpenXR manifest JSON was not found on disk.");
            continue;
        }

        if (cand == OpenXrRuntimeKind::SteamVR) {
            EnsureOpenVrPathRegistryHealthy();
        }

        bf1vr::Log(std::string("[OpenXR] Initial OpenXR runtime (") + OpenXrRuntimeKindToString(failedKind) +
                   ") failed with code " + std::to_string(firstFailure) +
                   " (headset unavailable or runtime load error). Detected live compositor '" +
                   OpenXrRuntimeKindToString(cand) + "'; falling back via XR_RUNTIME_JSON -> " +
                   WideToUtf8(manifestPath) + " and retrying once.");
        if (preflight.highIntegrity) {
            bf1vr::Log("[OpenXR WARNING] Process is elevated (High Integrity): Khronos OpenXR Loader ignores "
                       "XR_RUNTIME_JSON fallback in elevated processes.");
        }

        SetEnvironmentVariableW(L"XR_RUNTIME_JSON", manifestPath.c_str());
        g_autoOverrodeRuntimeEnv = true;

        XrResult retryFailure = XR_SUCCESS;
        if (TryInitializeInstanceAndSystemOnce(retryFailure)) {
            bf1vr::Log(std::string("[OpenXR] Automatic runtime fallback to ") +
                       OpenXrRuntimeKindToString(cand) + " succeeded!");
            return true;
        }

        bf1vr::Log(std::string("[OpenXR ERROR] Fallback retry on ") + OpenXrRuntimeKindToString(cand) +
                   " also failed with code: " + std::to_string(retryFailure));
        Shutdown();
        return false; // Retry once only
    }

    return false;
}

bool XrContext::InitializeSessionAndSwapchains(render::D3D11Device& d3d11) {
    return InitializeSessionAndSwapchains(d3d11.GetDevice());
}

bool XrContext::InitializeSessionAndSwapchains(ID3D11Device* device) {
    if (!device) return false;

    // 校验并记录系统中所有 DXGI 适配器、BF1 D3D11Device 所在显卡 LUID 与 OpenXR 头显要求显卡 LUID
    const std::vector<DxgiAdapterInfo> allAdapters = EnumerateDxgiAdapters();
    for (size_t i = 0; i < allAdapters.size(); ++i) {
        const auto& a = allAdapters[i];
        std::ostringstream aoss;
        aoss << "[OpenXR] DXGI Adapter[" << i << "]: '" << a.description
             << "' VRAM=" << a.dedicatedVramMB << " MB"
             << " LUID=(" << a.luid.HighPart << ":" << a.luid.LowPart << ")"
             << (a.isSoftware ? " [Software]" : " [Hardware]");
        bf1vr::Log(aoss.str());
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) && dxgiDevice) {
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) {
                const std::string bf1GpuName = WideToUtf8(desc.Description);
                const uint64_t bf1VramMB = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ull * 1024ull);
                const bool xrLuidNonZero = !LuidIsZero(m_graphicsRequirements.adapterLuid);
                const bool luidMatch = LuidEquals(desc.AdapterLuid, m_graphicsRequirements.adapterLuid);
                const DxgiAdapterInfo* xrAdapter = xrLuidNonZero
                    ? FindAdapterByLuid(allAdapters, m_graphicsRequirements.adapterLuid)
                    : nullptr;

                std::ostringstream oss;
                oss << "[OpenXR] D3D11 Adapter: '" << bf1GpuName << "' (" << bf1VramMB << " MB)"
                    << " LUID=(" << desc.AdapterLuid.HighPart << ":" << desc.AdapterLuid.LowPart
                    << "), XR Required Adapter: '";
                if (xrAdapter) {
                    oss << xrAdapter->description << "' (" << xrAdapter->dedicatedVramMB << " MB)";
                } else if (!xrLuidNonZero) {
                    oss << "<unspecified/any>'";
                } else {
                    oss << "<unresolved>'";
                }
                oss << " LUID=(" << m_graphicsRequirements.adapterLuid.HighPart << ":"
                    << m_graphicsRequirements.adapterLuid.LowPart << "), Match=" << (luidMatch ? "YES" : "NO");
                bf1vr::Log(oss.str());

                if (xrLuidNonZero && !luidMatch) {
                    const std::string xrGpuLabel = xrAdapter
                        ? (xrAdapter->description + " (" + std::to_string(xrAdapter->dedicatedVramMB) + " MB)")
                        : ("LUID " + std::to_string(m_graphicsRequirements.adapterLuid.HighPart) + ":" +
                           std::to_string(m_graphicsRequirements.adapterLuid.LowPart));
                    bf1vr::Log(
                        "[OpenXR ERROR] Dual-GPU / Optimus LUID MISMATCH detected! "
                        "BF1 D3D11 device is bound to '" + bf1GpuName + "' (" + std::to_string(bf1VramMB) + " MB), "
                        "but OpenXR runtime '" + (m_runtimeName.empty() ? "<unknown>" : m_runtimeName) +
                        "' requires '" + xrGpuLabel + "'. "
                        "Action required: enable dGPU Direct / MUX Switch on hybrid laptops, set High-Performance GPU "
                        "preference for bf1.exe in Windows Settings -> System -> Display -> Graphics (or via BF1VRLauncher), "
                        "and ensure your VR streaming runtime runs on the same discrete GPU.");
                }
            }
        }
    }

    XrGraphicsBindingD3D11KHR binding{ XR_TYPE_GRAPHICS_BINDING_D3D11_KHR };
    binding.device = device;

    XrSessionCreateInfo sessionCreateInfo{ XR_TYPE_SESSION_CREATE_INFO };
    sessionCreateInfo.next = &binding;
    sessionCreateInfo.systemId = m_systemId;

    XR_CHECK(xrCreateSession(m_instance, &sessionCreateInfo, &m_session));
    bf1vr::Log("[OpenXR] Session created successfully.");

    // 枚举可用参考空间
    uint32_t spaceCount = 0;
    XR_CHECK(xrEnumerateReferenceSpaces(m_session, 0, &spaceCount, nullptr));
    std::vector<XrReferenceSpaceType> spaces(spaceCount);
    XR_CHECK(xrEnumerateReferenceSpaces(m_session, spaceCount, &spaceCount, spaces.data()));

    XrReferenceSpaceType chosenSpace = XR_REFERENCE_SPACE_TYPE_LOCAL;
    for (auto space : spaces) {
        if (space == XR_REFERENCE_SPACE_TYPE_STAGE) {
            chosenSpace = XR_REFERENCE_SPACE_TYPE_STAGE;
            break;
        }
    }

    XrReferenceSpaceCreateInfo spaceCreateInfo{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    spaceCreateInfo.referenceSpaceType = chosenSpace;
    spaceCreateInfo.poseInReferenceSpace.orientation = { 0.0f, 0.0f, 0.0f, 1.0f };
    spaceCreateInfo.poseInReferenceSpace.position = { 0.0f, 0.0f, 0.0f };

    XR_CHECK(xrCreateReferenceSpace(m_session, &spaceCreateInfo, &m_appSpace));
    bf1vr::Log(std::string("[OpenXR] App reference space created: ") +
              (chosenSpace == XR_REFERENCE_SPACE_TYPE_STAGE ? "STAGE" : "LOCAL"));

    // 同时创建 View 参考空间
    spaceCreateInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR_CHECK(xrCreateReferenceSpace(m_session, &spaceCreateInfo, &m_viewSpace));

    // 枚举支持的 Swapchain 格式：优先选择 _SRGB 格式以确保 SteamVR 与 PICO 合成器线性色彩空间一致（避免双重 Gamma 泛白）
    uint32_t formatCount = 0;
    XR_CHECK(xrEnumerateSwapchainFormats(m_session, 0, &formatCount, nullptr));
    std::vector<int64_t> formats(formatCount);
    XR_CHECK(xrEnumerateSwapchainFormats(m_session, formatCount, &formatCount, formats.data()));

    const int64_t preferredFormats[] = {
        DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
        DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
        DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT_B8G8R8A8_UNORM
    };

    int64_t chosenFormat = 0;
    for (int64_t pref : preferredFormats) {
        for (int64_t f : formats) {
            if (f == pref) {
                chosenFormat = f;
                break;
            }
        }
        if (chosenFormat != 0) break;
    }
    if (chosenFormat == 0 && !formats.empty()) {
        chosenFormat = formats[0];
    }

    m_swapchainFormat = static_cast<DXGI_FORMAT>(chosenFormat);
    bf1vr::Log(std::string("[OpenXR] Selected Swapchain format: ") + std::to_string(chosenFormat) +
               (IsSwapchainSRGB() ? " (sRGB)" : " (Linear/UNORM)"));

    // 为双眼创建 Swapchain 与 D3D11 视图资源
    m_eyeResources.resize(m_viewConfigViews.size());
    for (size_t i = 0; i < m_viewConfigViews.size(); ++i) {
        auto& eye = m_eyeResources[i];
        eye.width = m_viewConfigViews[i].recommendedImageRectWidth;
        eye.height = m_viewConfigViews[i].recommendedImageRectHeight;

        XrSwapchainCreateInfo swapchainInfo{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
        swapchainInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        swapchainInfo.format = chosenFormat;
        swapchainInfo.sampleCount = 1;
        swapchainInfo.width = eye.width;
        swapchainInfo.height = eye.height;
        swapchainInfo.faceCount = 1;
        swapchainInfo.arraySize = 1;
        swapchainInfo.mipCount = 1;

        XR_CHECK(xrCreateSwapchain(m_session, &swapchainInfo, &eye.swapchain));

        uint32_t imageCount = 0;
        XR_CHECK(xrEnumerateSwapchainImages(eye.swapchain, 0, &imageCount, nullptr));
        std::vector<XrSwapchainImageD3D11KHR> images(imageCount, { XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR });
        XR_CHECK(xrEnumerateSwapchainImages(
            eye.swapchain,
            imageCount,
            &imageCount,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())
        ));

        eye.textureList.resize(imageCount);
        eye.rtvList.resize(imageCount);
        for (uint32_t j = 0; j < imageCount; ++j) {
            eye.textureList[j] = images[j].texture;
            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
            rtvDesc.Format = static_cast<DXGI_FORMAT>(chosenFormat);
            rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            HRESULT hr = device->CreateRenderTargetView(images[j].texture, &rtvDesc, &eye.rtvList[j]);
            if (FAILED(hr)) {
                bf1vr::Log(std::string("[OpenXR ERROR] Failed to create RTV for eye ") + std::to_string(i));
                return false;
            }
        }

        // 创建匹配的深度模板缓冲
        D3D11_TEXTURE2D_DESC depthDesc{};
        depthDesc.Width = eye.width;
        depthDesc.Height = eye.height;
        depthDesc.MipLevels = 1;
        depthDesc.ArraySize = 1;
        depthDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        depthDesc.SampleDesc.Count = 1;
        depthDesc.Usage = D3D11_USAGE_DEFAULT;
        depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

        HRESULT hr = device->CreateTexture2D(&depthDesc, nullptr, &eye.depthTexture);
        if (FAILED(hr)) {
            bf1vr::Log(std::string("[OpenXR ERROR] Failed to create depth texture for eye ") + std::to_string(i));
            return false;
        }

        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        dsvDesc.Format = depthDesc.Format;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        hr = device->CreateDepthStencilView(eye.depthTexture.Get(), &dsvDesc, &eye.dsv);
        if (FAILED(hr)) {
            bf1vr::Log(std::string("[OpenXR ERROR] Failed to create DSV for eye ") + std::to_string(i));
            return false;
        }
    }

    bf1vr::Log("[OpenXR] Stereo swapchains and render resources created successfully.");
    return true;
}

void XrContext::PollEvents(bool& outExitRequested) {
    outExitRequested = false;

    XrEventDataBuffer eventBuffer{ XR_TYPE_EVENT_DATA_BUFFER };
    while (xrPollEvent(m_instance, &eventBuffer) == XR_SUCCESS) {
        if (eventBuffer.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            auto stateChange = reinterpret_cast<XrEventDataSessionStateChanged*>(&eventBuffer);
            m_sessionState = stateChange->state;
            bf1vr::Log(std::string("[OpenXR] Session state changed to: ") + std::to_string(m_sessionState));

            if (m_sessionState == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo beginInfo{ XR_TYPE_SESSION_BEGIN_INFO };
                beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                XrResult beginRes = xrBeginSession(m_session, &beginInfo);
                if (XR_SUCCEEDED(beginRes)) {
                    m_isSessionRunning = true;
                    bf1vr::Log("[OpenXR] xrBeginSession succeeded. Session is running!");
                } else {
                    bf1vr::Log(std::string("[OpenXR ERROR] xrBeginSession failed with code: ") + std::to_string(beginRes));
                }
            } else if (m_sessionState == XR_SESSION_STATE_STOPPING) {
                xrEndSession(m_session);
                m_isSessionRunning = false;
                bf1vr::Log("[OpenXR] xrEndSession executed.");
            } else if (m_sessionState == XR_SESSION_STATE_EXITING || m_sessionState == XR_SESSION_STATE_LOSS_PENDING) {
                outExitRequested = true;
            }
        } else if (eventBuffer.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
            m_interactionProfileChanged = true;
            bf1vr::Log("[OpenXR] Active interaction profile changed event received.");
        }
        eventBuffer = { XR_TYPE_EVENT_DATA_BUFFER };
    }
}

bool XrContext::IsExtensionEnabled(const char* extensionName) const {
    if (!extensionName) return false;
    for (const auto& ext : m_enabledExtensions) {
        if (ext == extensionName) {
            return true;
        }
    }
    return false;
}

bool XrContext::ConsumeInteractionProfileChanged() {
    const bool changed = m_interactionProfileChanged;
    m_interactionProfileChanged = false;
    return changed;
}

bool XrContext::BeginFrame(XrFrameState& outFrameState) {
    if (!m_isSessionRunning) {
        return false;
    }

    XrFrameWaitInfo waitInfo{ XR_TYPE_FRAME_WAIT_INFO };
    outFrameState.type = XR_TYPE_FRAME_STATE;
    XR_CHECK(xrWaitFrame(m_session, &waitInfo, &outFrameState));

    XrFrameBeginInfo beginInfo{ XR_TYPE_FRAME_BEGIN_INFO };
    XR_CHECK(xrBeginFrame(m_session, &beginInfo));
    return true;
}

bool XrContext::LocateViews(XrTime predictedDisplayTime, std::vector<XrView>& outViews) {
    XrViewLocateInfo locateInfo{ XR_TYPE_VIEW_LOCATE_INFO };
    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locateInfo.displayTime = predictedDisplayTime;
    locateInfo.space = m_appSpace;

    XrViewState viewState{ XR_TYPE_VIEW_STATE };
    uint32_t viewCount = static_cast<uint32_t>(m_viewConfigViews.size());
    outViews.resize(viewCount, { XR_TYPE_VIEW });

    XR_CHECK(xrLocateViews(m_session, &locateInfo, &viewState, viewCount, &viewCount, outViews.data()));

    if ((viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0) {
        return false;
    }
    if ((viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) == 0) {
        for (auto& v : outViews) {
            v.pose.position = { 0.0f, 0.0f, 0.0f };
        }
    }

    return true;
}

bool XrContext::EndFrame(XrTime predictedDisplayTime,
                         const std::vector<XrCompositionLayerProjectionView>& projectionViews,
                         bool shouldRender) {
    XrFrameEndInfo endInfo{ XR_TYPE_FRAME_END_INFO };
    endInfo.displayTime = predictedDisplayTime;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;

    XrCompositionLayerProjection layer{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    const XrCompositionLayerBaseHeader* layers[] = {
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer)
    };

    if (shouldRender && !projectionViews.empty()) {
        layer.space = m_appSpace;
        layer.viewCount = static_cast<uint32_t>(projectionViews.size());
        layer.views = projectionViews.data();

        endInfo.layerCount = 1;
        endInfo.layers = layers;
    } else {
        endInfo.layerCount = 0;
        endInfo.layers = nullptr;
    }

    XR_CHECK(xrEndFrame(m_session, &endInfo));
    return true;
}

void XrContext::Shutdown() {
    for (auto& eye : m_eyeResources) {
        eye.rtvList.clear();
        eye.dsv.Reset();
        eye.depthTexture.Reset();
        if (eye.swapchain != XR_NULL_HANDLE) {
            xrDestroySwapchain(eye.swapchain);
            eye.swapchain = XR_NULL_HANDLE;
        }
    }
    m_eyeResources.clear();

    if (m_appSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_appSpace);
        m_appSpace = XR_NULL_HANDLE;
    }
    if (m_viewSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_viewSpace);
        m_viewSpace = XR_NULL_HANDLE;
    }
    if (m_session != XR_NULL_HANDLE) {
        xrDestroySession(m_session);
        m_session = XR_NULL_HANDLE;
    }
    if (m_instance != XR_NULL_HANDLE) {
        xrDestroyInstance(m_instance);
        m_instance = XR_NULL_HANDLE;
    }
    m_systemId = XR_NULL_SYSTEM_ID;
    m_pfnGetD3D11GraphicsRequirementsKHR = nullptr;
    m_graphicsRequirements = { XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR };
    m_viewConfigViews.clear();
    m_isSessionRunning = false;
    m_interactionProfileChanged = false;
    m_sessionState = XR_SESSION_STATE_UNKNOWN;
    m_runtimeName.clear();
    m_enabledExtensions.clear();
}

} // namespace bf1vr::xr
