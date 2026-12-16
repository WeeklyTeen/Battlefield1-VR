#include "XrContext.hpp"
#include "../module/Logger.hpp"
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

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool FileExistsWide(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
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

bool IsSteamVrProcessRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool running = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"vrserver.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"vrcompositor.exe") == 0)
            {
                running = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return running;
}

std::wstring QueryRegistryActiveRuntime() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return {};
    }

    DWORD type = 0;
    DWORD byteSize = 0;
    std::wstring result;
    if (RegQueryValueExW(hKey, L"ActiveRuntime", nullptr, &type, nullptr, &byteSize) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && byteSize >= sizeof(wchar_t))
    {
        std::vector<wchar_t> buf(byteSize / sizeof(wchar_t) + 1, L'\0');
        if (RegQueryValueExW(hKey, L"ActiveRuntime", nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &byteSize) == ERROR_SUCCESS) {
            result = buf.data();
        }
    }
    RegCloseKey(hKey);
    return result;
}

std::wstring FindSteamXrManifestPath() {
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
            std::string lowerUtf8 = ToLowerAscii(WideToUtf8(candidate));
            if (lowerUtf8.find("steamxr_win64.json") != std::string::npos && FileExistsWide(candidate)) {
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

    if (!fallbackExisting.empty()) {
        return fallbackExisting;
    }

    // Check HKCU\Software\Valve\Steam -> SteamPath
    HKEY hSteam = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &hSteam) == ERROR_SUCCESS) {
        wchar_t steamPath[MAX_PATH]{};
        DWORD byteSize = sizeof(steamPath);
        DWORD type = 0;
        if (RegQueryValueExW(hSteam, L"SteamPath", nullptr, &type, reinterpret_cast<LPBYTE>(steamPath), &byteSize) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ))
        {
            std::wstring candidate = std::wstring(steamPath) + L"\\steamapps\\common\\SteamVR\\steamxr_win64.json";
            for (wchar_t& ch : candidate) {
                if (ch == L'/') ch = L'\\';
            }
            if (FileExistsWide(candidate)) {
                RegCloseKey(hSteam);
                return candidate;
            }
        }
        RegCloseKey(hSteam);
    }

    const std::wstring defaultPath = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win64.json";
    if (FileExistsWide(defaultPath)) {
        return defaultPath;
    }
    return {};
}

std::wstring GetEnvVarWide(const wchar_t* name) {
    DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (len <= 1) return {};
    std::wstring val(len - 1, L'\0');
    GetEnvironmentVariableW(name, val.data(), len);
    return val;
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

// 若检测到 SteamVR (vrserver / vrcompositor) 正在运行，但注册表默认 OpenXR Runtime 指向其他运行时
// （例如 PICO Connect 直连 picostreaming-openxr.json 会强杀正在运行的 SteamVR 抢占串流通道），
// 则在调用任何 xr* Loader 函数之前自动通过 XR_RUNTIME_JSON 路由至 SteamVR OpenXR (steamxr_win64.json)。
void ConfigureRuntimeSelectionForActiveCompositor() {
    static bool s_autoOverrodeRuntimeEnv = false;

    DisarmEaIgoSharedMemoryBeforeXrSpawn();
    EnsureOpenVrPathRegistryHealthy();

    const std::wstring currentEnv = GetEnvVarWide(L"XR_RUNTIME_JSON");
    if (!currentEnv.empty() && !s_autoOverrodeRuntimeEnv) {
        bf1vr::Log("[OpenXR] Respecting user-defined XR_RUNTIME_JSON: " + WideToUtf8(currentEnv));
        return;
    }

    const std::wstring activeRuntime = QueryRegistryActiveRuntime();
    const std::string activeRuntimeUtf8 = WideToUtf8(activeRuntime);
    const bool steamVrRunning = IsSteamVrProcessRunning();
    const bool highIntegrity = IsCurrentProcessHighIntegrity();

    bf1vr::Log(std::string("[OpenXR] Runtime preflight: ActiveRuntime='") +
               (activeRuntimeUtf8.empty() ? "<unset>" : activeRuntimeUtf8) +
               "', SteamVRRunning=" + (steamVrRunning ? "1" : "0") +
               ", HighIntegrity=" + (highIntegrity ? "1" : "0"));

    if (steamVrRunning) {
        const bool alreadySteamXr = (ToLowerAscii(activeRuntimeUtf8).find("steamxr_win64.json") != std::string::npos);
        if (!alreadySteamXr) {
            const std::wstring steamXrJson = FindSteamXrManifestPath();
            if (!steamXrJson.empty()) {
                SetEnvironmentVariableW(L"XR_RUNTIME_JSON", steamXrJson.c_str());
                s_autoOverrodeRuntimeEnv = true;
                bf1vr::Log("[OpenXR] Active SteamVR session detected while registry ActiveRuntime points elsewhere! "
                           "Auto-routing XR_RUNTIME_JSON -> " + WideToUtf8(steamXrJson));
                if (highIntegrity) {
                    bf1vr::Log("[OpenXR WARNING] Process is running Elevated (High Integrity): Khronos OpenXR Loader "
                               "ignores XR_RUNTIME_JSON in elevated processes. Please set SteamVR as Default OpenXR Runtime "
                               "in SteamVR Settings -> OpenXR!");
                }
            } else {
                bf1vr::Log("[OpenXR WARNING] SteamVR is running, but steamxr_win64.json was not found on disk.");
            }
        } else if (s_autoOverrodeRuntimeEnv) {
            SetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr);
            s_autoOverrodeRuntimeEnv = false;
        }
    } else if (s_autoOverrodeRuntimeEnv) {
        SetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr);
        s_autoOverrodeRuntimeEnv = false;
        bf1vr::Log("[OpenXR] SteamVR is no longer running; cleared auto XR_RUNTIME_JSON override.");
    }
}

} // namespace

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

bool XrContext::CheckExtensionSupported(const char* extensionName) {
    uint32_t extensionCount = 0;
    XrResult res = xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr);
    if (XR_FAILED(res)) {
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

bool XrContext::InitializeInstanceAndSystem() {
    // 必须在任何 xr* 函数触发 Khronos OpenXR Loader 加载运行时 DLL 之前完成当前活跃合成器路由
    ConfigureRuntimeSelectionForActiveCompositor();

    // 检查是否支持 XR_KHR_D3D11_enable 扩展
    if (!CheckExtensionSupported(XR_KHR_D3D11_ENABLE_EXTENSION_NAME)) {
        bf1vr::Log(std::string("[OpenXR ERROR] Runtime does not support ") + XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
        return false;
    }

    std::vector<const char*> enabledExtensions = {
        XR_KHR_D3D11_ENABLE_EXTENSION_NAME
    };

    // 枚举并按运行时支持情况启用可选手柄交互扩展 (PICO 4 / HP Reverb G2 等)
    const char* optionalControllerExtensions[] = {
        XR_BD_CONTROLLER_INTERACTION_EXTENSION_NAME,
        XR_EXT_HP_MIXED_REALITY_CONTROLLER_EXTENSION_NAME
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

    XR_CHECK(xrCreateInstance(&createInfo, &m_instance));

    XrInstanceProperties instanceProps{ XR_TYPE_INSTANCE_PROPERTIES };
    if (XR_SUCCEEDED(xrGetInstanceProperties(m_instance, &instanceProps))) {
        std::ostringstream oss;
        oss << "[OpenXR] XrInstance created. Loaded Runtime: '" << instanceProps.runtimeName
            << "' (v" << XR_VERSION_MAJOR(instanceProps.runtimeVersion) << "."
            << XR_VERSION_MINOR(instanceProps.runtimeVersion) << "."
            << XR_VERSION_PATCH(instanceProps.runtimeVersion) << ")";
        bf1vr::Log(oss.str());
    } else {
        bf1vr::Log("[OpenXR] XrInstance created successfully.");
    }

    // 获取 System
    XrSystemGetInfo systemGetInfo{ XR_TYPE_SYSTEM_GET_INFO };
    systemGetInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(m_instance, &systemGetInfo, &m_systemId));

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

bool XrContext::InitializeSessionAndSwapchains(render::D3D11Device& d3d11) {
    return InitializeSessionAndSwapchains(d3d11.GetDevice());
}

bool XrContext::InitializeSessionAndSwapchains(ID3D11Device* device) {
    if (!device) return false;

    // 校验并记录 BF1 D3D11Device 所在显卡 LUID 与 OpenXR 头显显卡 LUID
    ComPtr<IDXGIDevice> dxgiDevice;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) && dxgiDevice) {
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) {
                const bool luidMatch =
                    (desc.AdapterLuid.LowPart == m_graphicsRequirements.adapterLuid.LowPart) &&
                    (desc.AdapterLuid.HighPart == m_graphicsRequirements.adapterLuid.HighPart);
                std::ostringstream oss;
                oss << "[OpenXR] D3D11 Adapter: '" << WideToUtf8(desc.Description)
                    << "' LUID=(" << desc.AdapterLuid.HighPart << ":" << desc.AdapterLuid.LowPart
                    << "), XR Required LUID=(" << m_graphicsRequirements.adapterLuid.HighPart << ":"
                    << m_graphicsRequirements.adapterLuid.LowPart << "), Match=" << (luidMatch ? "YES" : "NO");
                bf1vr::Log(oss.str());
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
    m_isSessionRunning = false;
    m_interactionProfileChanged = false;
    m_sessionState = XR_SESSION_STATE_UNKNOWN;
    m_enabledExtensions.clear();
}

} // namespace bf1vr::xr
