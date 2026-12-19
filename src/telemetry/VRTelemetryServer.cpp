#include "VRTelemetryServer.hpp"
#include "../module/Logger.hpp"
#include "../render/PngSaver.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace bf1vr::telemetry {

namespace {

uint64_t NowEpochMs() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b";  break;
        case '\f': out += "\\f";  break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string SanitizeTag(const std::string& raw) {
    std::string out;
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-')
        {
            out.push_back(c);
        }
        if (out.size() >= 32) break;
    }
    return out.empty() ? "manual" : out;
}

// Lightweight JSON flat field extractor for simple command objects: {"cmd":"set","key":"...","value":...}
bool ExtractJsonField(const std::string& json, const char* key, std::string& outVal) {
    outVal.clear();
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size()) return false;

    if (json[pos] == '"') {
        ++pos;
        while (pos < json.size() && json[pos] != '"') {
            if (json[pos] == '\\' && pos + 1 < json.size()) {
                ++pos;
            }
            outVal.push_back(json[pos++]);
        }
        return true;
    }

    size_t end = pos;
    while (end < json.size() && json[end] != ',' && json[end] != '}' &&
           json[end] != ' ' && json[end] != '\r' && json[end] != '\n' && json[end] != '\t')
    {
        ++end;
    }
    outVal = json.substr(pos, end - pos);
    return !outVal.empty();
}

std::string Vec3ToJson(const DirectX::XMFLOAT3& v) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4)
        << "[" << (std::isfinite(v.x) ? v.x : 0.0f)
        << "," << (std::isfinite(v.y) ? v.y : 0.0f)
        << "," << (std::isfinite(v.z) ? v.z : 0.0f) << "]";
    return oss.str();
}

std::string XrVec3ToJson(const XrVector3f& v) {
    return Vec3ToJson(DirectX::XMFLOAT3(v.x, v.y, v.z));
}

void CopyFixedStr(char* dst, size_t dstSize, const std::string& src) noexcept {
    if (!dst || dstSize == 0) return;
    const size_t n = (std::min)(dstSize - 1, src.size());
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

const char* CameraKindName(bf1::ActiveCameraKind kind) noexcept {
    switch (kind) {
    case bf1::ActiveCameraKind::InfantryFirstPerson:     return "InfantryFirstPerson";
    case bf1::ActiveCameraKind::VehicleOrTurret3D:       return "VehicleOrTurret3D";
    case bf1::ActiveCameraKind::ForcedCutsceneOrDeath3D: return "ForcedCutsceneOrDeath3D";
    default:                                             return "NoneOrMenu";
    }
}

void EnsureDirectoryTree(const std::string& dirPath) {
    std::string cur;
    for (size_t i = 0; i < dirPath.size(); ++i) {
        char c = dirPath[i];
        cur.push_back(c);
        if ((c == '\\' || c == '/') && cur.size() > 3) {
            CreateDirectoryA(cur.c_str(), nullptr);
        }
    }
    if (!cur.empty()) {
        CreateDirectoryA(cur.c_str(), nullptr);
    }
}

} // namespace

VRTelemetryServer::~VRTelemetryServer() {
    Stop();
}

std::string VRTelemetryServer::GetCapturesRootDir() {
    wchar_t modPath[MAX_PATH]{};
    HMODULE hMod = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&VRTelemetryServer::GetCapturesRootDir),
            &hMod) && hMod)
    {
        GetModuleFileNameW(hMod, modPath, MAX_PATH);
    } else {
        GetModuleFileNameW(nullptr, modPath, MAX_PATH);
    }

    std::wstring wdir(modPath);
    const size_t slash = wdir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        wdir.resize(slash);
    }

    // Resolve NTFS directory junction (e.g. Steam symlink -> real sandbox path) to canonical physical path
    HANDLE hDir = CreateFileW(
        wdir.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (hDir != INVALID_HANDLE_VALUE) {
        wchar_t finalBuf[MAX_PATH * 2]{};
        constexpr DWORD kFinalBufCap = static_cast<DWORD>(sizeof(finalBuf) / sizeof(wchar_t));
        const DWORD len = GetFinalPathNameByHandleW(hDir, finalBuf, kFinalBufCap, FILE_NAME_NORMALIZED);
        CloseHandle(hDir);
        if (len > 0 && len < kFinalBufCap) {
            std::wstring resolved(finalBuf, len);
            if (resolved.rfind(L"\\\\?\\UNC\\", 0) == 0) {
                resolved = L"\\\\" + resolved.substr(8);
            } else if (resolved.rfind(L"\\\\?\\", 0) == 0) {
                resolved = resolved.substr(4);
            }
            if (!resolved.empty()) {
                wdir = std::move(resolved);
            }
        }
    }

    wdir += L"\\captures";

    char utf8[MAX_PATH * 2]{};
    WideCharToMultiByte(CP_UTF8, 0, wdir.c_str(), -1, utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr);
    return std::string(utf8);
}

bool VRTelemetryServer::ParseRemoteActionName(const std::string& name, RemoteActionRequest& outReq) {
    outReq = RemoteActionRequest{};
    const std::string key = ToLowerAscii(name);
    outReq.name = name;

    if (key == "reload" || key == "r") {
        outReq.action = input::GameplayAction::Reload;
        return true;
    }
    if (key == "togglefiremode" || key == "firemode" || key == "v") {
        outReq.action = input::GameplayAction::ToggleFireMode;
        return true;
    }
    if (key == "switchprimary" || key == "primary" || key == "1") {
        outReq.action = input::GameplayAction::SwitchPrimaryWeapon;
        return true;
    }
    if (key == "switchsecondary" || key == "secondary" || key == "2") {
        outReq.action = input::GameplayAction::SwitchSecondaryWeapon;
        return true;
    }
    if (key == "gadget1" || key == "equipgadget1" || key == "3") {
        outReq.action = input::GameplayAction::EquipGadget1;
        return true;
    }
    if (key == "gadget2" || key == "equipgadget2" || key == "4") {
        outReq.action = input::GameplayAction::EquipGadget2;
        return true;
    }
    if (key == "grenade" || key == "equiporthrowgrenade" || key == "g") {
        outReq.action = input::GameplayAction::EquipOrThrowGrenade;
        return true;
    }
    if (key == "gasmask" || key == "togglegasmask" || key == "t") {
        outReq.action = input::GameplayAction::ToggleGasMask;
        return true;
    }
    if (key == "interact" || key == "entervehicle" || key == "e") {
        outReq.action = input::GameplayAction::InteractOrEnterVehicle;
        return true;
    }
    if (key == "exitvehicle") {
        outReq.action = input::GameplayAction::ExitVehicle;
        return true;
    }
    if (key == "melee" || key == "meleeattack" || key == "f") {
        outReq.action = input::GameplayAction::MeleeAttack;
        return true;
    }
    if (key == "equipmelee" || key == "equipmeleeweapon") {
        outReq.action = input::GameplayAction::EquipMeleeWeapon;
        return true;
    }
    if (key == "spot" || key == "spottarget" || key == "q") {
        outReq.action = input::GameplayAction::SpotTarget;
        return true;
    }
    if (key == "crouch" || key == "togglecrouch") {
        outReq.action = input::GameplayAction::ToggleCrouch;
        return true;
    }
    if (key == "prone" || key == "toggleprone" || key == "z") {
        outReq.action = input::GameplayAction::ToggleProne;
        return true;
    }
    if (key == "bigmap" || key == "togglebigmap" || key == "m") {
        outReq.action = input::GameplayAction::ToggleBigMap;
        return true;
    }
    if (key == "pause" || key == "pausemenu" || key == "esc") {
        outReq.action = input::GameplayAction::PauseMenu;
        return true;
    }
    if (key == "recenter" || key == "recenterhmd") {
        outReq.action = input::GameplayAction::RecenterHmdAndStandingHeight;
        return true;
    }
    if (key == "jump" || key == "jumpvault" || key == "space") {
        outReq.action = input::GameplayAction::JumpVault;
        return true;
    }
    if (key == "toggledebughud" || key == "debughud" || key == "debug") {
        outReq.action = input::GameplayAction::ToggleDebugHud;
        return true;
    }
    if (key == "fire" || key == "shoot") {
        outReq.triggerFirePulse = true;
        return true;
    }
    return false;
}

bool VRTelemetryServer::Start(VRConfigStore* configStore) {
    if (m_running.exchange(true)) return true;
    m_configStore = configStore;

    {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        m_ring.assign(kTelemetryRingCapacity, TelemetryRingEntry{});
        m_ringWritePos = 0;
        m_ringCount = 0;
    }

    // Create lock-free Shared Memory block (`Local\BF1VR_SharedState`)
    m_shmHandle = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, static_cast<DWORD>(sizeof(SharedTelemetryBlock)),
        kTelemetrySharedMemName);
    if (m_shmHandle) {
        m_shmView = static_cast<SharedTelemetryBlock*>(
            MapViewOfFile(m_shmHandle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedTelemetryBlock)));
        if (m_shmView) {
            std::memset(m_shmView, 0, sizeof(SharedTelemetryBlock));
            m_shmView->magic = kTelemetrySharedMagic;
            m_shmView->version = kTelemetrySharedVersion;
            m_shmView->structSize = static_cast<uint32_t>(sizeof(SharedTelemetryBlock));
        }
    }

    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_pipeThread = std::thread(&VRTelemetryServer::PipeServerThreadMain, this);

    bf1vr::Log("[VRTelemetryServer] Started Named Pipe (\\\\.\\pipe\\BF1VR_Telemetry) & SharedMemory (Local\\BF1VR_SharedState).");
    return true;
}

void VRTelemetryServer::Stop() {
    if (!m_running.exchange(false)) return;

    if (m_stopEvent) {
        SetEvent(m_stopEvent);
    }
    {
        std::lock_guard<std::mutex> lock(m_captureMutex);
        m_captureCv.notify_all();
    }
    if (m_pipeThread.joinable()) {
        m_pipeThread.join();
    }
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
    if (m_shmView) {
        UnmapViewOfFile(m_shmView);
        m_shmView = nullptr;
    }
    if (m_shmHandle) {
        CloseHandle(m_shmHandle);
        m_shmHandle = nullptr;
    }
    m_captureStagingTex.Reset();
    bf1vr::Log("[VRTelemetryServer] Stopped telemetry server cleanly.");
}

void VRTelemetryServer::PublishFrameSample(const TelemetryFrameSample& sample) {
    if (!m_running.load(std::memory_order_relaxed)) return;

    const uint64_t tsMs = NowEpochMs();
    const float dtMs = std::clamp(sample.dtSeconds * 1000.0f, 0.1f, 500.0f);

    uint32_t curRingWrites = 0;
    uint32_t curCaptures = 0;

    {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        m_latestSample = sample;

        if (!m_ring.empty()) {
            TelemetryRingEntry& e = m_ring[m_ringWritePos];
            e.frameIndex         = sample.frameIndex;
            e.timestampMs        = tsMs;
            e.dtMs               = dtMs;
            e.xrSessionState     = sample.xrSessionState;
            e.xrFocused          = sample.xrFocused;
            e.viewMode           = sample.viewMode;
            e.cameraKind         = static_cast<uint32_t>(sample.weaponState.cameraKind);
            e.liveButtonBits     = sample.liveButtonBits;
            e.leftStickX         = sample.leftStick.x;
            e.leftStickY         = sample.leftStick.y;
            e.rightStickX        = sample.rightStick.x;
            e.rightStickY        = sample.rightStick.y;
            e.leftTrigger        = sample.leftTrigger;
            e.leftGrip           = sample.leftGrip;
            e.rightTrigger       = sample.rightTrigger;
            e.rightGrip          = sample.rightGrip;
            e.bodyZone           = static_cast<uint8_t>(sample.inputOutput.currentRightHandZone);
            e.isTwoHanded        = sample.inputOutput.foregrip.isTwoHandedGripping;
            e.isFiring           = sample.inputOutput.fireHeld;
            e.isPhysicalCrouching = sample.inputOutput.isPhysicalCrouching;
            e.nativeInputActive  = sample.weaponState.nativeBorderInputActive;
            e.hmdPos             = DirectX::XMFLOAT3(sample.hmdPose.position.x, sample.hmdPose.position.y, sample.hmdPose.position.z);
            e.leftHandPos        = DirectX::XMFLOAT3(sample.leftHandPose.position.x, sample.leftHandPose.position.y, sample.leftHandPose.position.z);
            e.rightHandPos       = DirectX::XMFLOAT3(sample.rightHandPose.position.x, sample.rightHandPose.position.y, sample.rightHandPose.position.z);
            e.health             = sample.weaponState.health;
            e.ammoInMag          = sample.weaponState.ammoInMag;
            e.ammoReserve        = sample.weaponState.ammoReserve;
            e.reticleHitDist     = sample.weaponState.reticleHitDistance;
            CopyFixedStr(e.lastAction, sizeof(e.lastAction), sample.lastActionName);

            m_ringWritePos = (m_ringWritePos + 1) % m_ring.size();
            if (m_ringCount < m_ring.size()) ++m_ringCount;
        }

        curRingWrites = static_cast<uint32_t>(m_ringCount);
        curCaptures = m_captureCount;
    }

    // Lock-free seqlock update of SharedTelemetryBlock (< 1us on TID_Dx)
    if (m_shmView) {
        auto* seqAtomic = reinterpret_cast<volatile LONG*>(&m_shmView->seq);
        const LONG nextOdd = (m_shmView->seq + 1) | 1;
        InterlockedExchange(seqAtomic, nextOdd);

        m_shmView->magic                    = kTelemetrySharedMagic;
        m_shmView->version                  = kTelemetrySharedVersion;
        m_shmView->structSize               = static_cast<uint32_t>(sizeof(SharedTelemetryBlock));
        m_shmView->frameIndex               = sample.frameIndex;
        m_shmView->timestampMs              = tsMs;
        m_shmView->frameMs                  = dtMs;
        m_shmView->fps                      = (dtMs > 0.01f) ? (1000.0f / dtMs) : 0.0f;
        m_shmView->renderWidth              = sample.renderWidth;
        m_shmView->renderHeight             = sample.renderHeight;
        m_shmView->xrSessionState           = sample.xrSessionState;
        m_shmView->xrFocused                = sample.xrFocused ? 1u : 0u;
        m_shmView->activeViewMode           = sample.viewMode;
        m_shmView->cameraKind               = static_cast<uint32_t>(sample.weaponState.cameraKind);
        m_shmView->validSoldier             = sample.weaponState.validSoldier ? 1u : 0u;
        m_shmView->validWeapon              = sample.weaponState.validWeapon ? 1u : 0u;
        m_shmView->health                   = sample.weaponState.health;
        m_shmView->maxHealth                = sample.weaponState.maxHealth;
        m_shmView->ammoInMag                = sample.weaponState.ammoInMag;
        m_shmView->ammoMagCapacity          = sample.weaponState.ammoMagCapacity;
        m_shmView->ammoReserve              = sample.weaponState.ammoReserve;
        m_shmView->reticleHitDistance       = sample.weaponState.reticleHitDistance;
        m_shmView->headWallFadeAlpha        = sample.weaponState.headWallFadeAlpha;
        m_shmView->torsoHiddenActive        = sample.weaponState.torsoHiddenActive ? 1u : 0u;
        m_shmView->armIkActive              = sample.weaponState.armIkActive ? 1u : 0u;
        m_shmView->weaponBoneOverrideActive = sample.weaponState.weaponBoneOverrideActive ? 1u : 0u;
        m_shmView->nativeBorderInputActive  = sample.weaponState.nativeBorderInputActive ? 1u : 0u;
        m_shmView->rayCasterActive          = sample.weaponState.rayCasterActive ? 1u : 0u;
        m_shmView->isTwoHandedGripping      = sample.inputOutput.foregrip.isTwoHandedGripping ? 1u : 0u;
        m_shmView->liveButtonBits           = sample.liveButtonBits;
        m_shmView->hmdPos[0]                = sample.hmdPose.position.x;
        m_shmView->hmdPos[1]                = sample.hmdPose.position.y;
        m_shmView->hmdPos[2]                = sample.hmdPose.position.z;
        m_shmView->leftHandPos[0]           = sample.leftHandPose.position.x;
        m_shmView->leftHandPos[1]           = sample.leftHandPose.position.y;
        m_shmView->leftHandPos[2]           = sample.leftHandPose.position.z;
        m_shmView->rightHandPos[0]          = sample.rightHandPose.position.x;
        m_shmView->rightHandPos[1]          = sample.rightHandPose.position.y;
        m_shmView->rightHandPos[2]          = sample.rightHandPose.position.z;
        m_shmView->ringWriteCount           = curRingWrites;
        m_shmView->captureCount             = curCaptures;
        CopyFixedStr(m_shmView->leftProfile, sizeof(m_shmView->leftProfile), sample.leftInteractionProfile);
        CopyFixedStr(m_shmView->rightProfile, sizeof(m_shmView->rightProfile), sample.rightInteractionProfile);
        CopyFixedStr(m_shmView->lastAction, sizeof(m_shmView->lastAction), sample.lastActionName);

        InterlockedExchange(seqAtomic, nextOdd + 1);
    }
}

uint64_t VRTelemetryServer::RequestBlackboxCapture(const std::string& tag) {
    std::lock_guard<std::mutex> lock(m_captureMutex);
    const uint64_t ticket = m_nextCaptureTicket++;
    m_pendingCaptureTicket = ticket;
    m_pendingCaptureTag = SanitizeTag(tag);
    return ticket;
}

bool VRTelemetryServer::SaveTextureToPngFile(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    ID3D11Texture2D* srcTex,
    const std::string& outPath)
{
    if (!device || !context || !srcTex) return false;

    D3D11_TEXTURE2D_DESC desc{};
    srcTex->GetDesc(&desc);
    if (desc.Width == 0 || desc.Height == 0) return false;

    if (!m_captureStagingTex ||
        m_captureStagingW != desc.Width ||
        m_captureStagingH != desc.Height ||
        m_captureStagingFmt != desc.Format)
    {
        m_captureStagingTex.Reset();
        D3D11_TEXTURE2D_DESC sd = desc;
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.SampleDesc.Count = 1;
        sd.SampleDesc.Quality = 0;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sd.MiscFlags = 0;
        if (FAILED(device->CreateTexture2D(&sd, nullptr, &m_captureStagingTex)) || !m_captureStagingTex) {
            return false;
        }
        m_captureStagingW = desc.Width;
        m_captureStagingH = desc.Height;
        m_captureStagingFmt = desc.Format;
    }

    context->CopyResource(m_captureStagingTex.Get(), srcTex);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(m_captureStagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }

    const bool isBgra =
        (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
         desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
         desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
         desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM);
    // Downsample 2x when > 1600px so blackbox eye PNG dumps stay fast (<20ms) without stuttering VR
    const bool downsample2x = (desc.Width > 1600u || desc.Height > 1600u);

    const bool ok = render::SaveRgbaToPng(
        outPath, desc.Width, desc.Height,
        static_cast<const uint8_t*>(mapped.pData),
        mapped.RowPitch, isBgra, downsample2x);
    context->Unmap(m_captureStagingTex.Get(), 0);
    return ok;
}

void VRTelemetryServer::ServicePendingCaptureOnDxThread(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    ID3D11Texture2D* leftEyeTex,
    ID3D11Texture2D* rightEyeTex,
    ID3D11Texture2D* fallbackTex)
{
    uint64_t ticket = 0;
    std::string tag;
    {
        std::lock_guard<std::mutex> lock(m_captureMutex);
        if (m_pendingCaptureTicket == 0) return;
        ticket = m_pendingCaptureTicket;
        tag = m_pendingCaptureTag;
        m_pendingCaptureTicket = 0;
    }

    // Build timestamped folder: <game_dir>\captures\YYYYMMDD_HHMMSS_<tag>
    const std::time_t nowSec = std::time(nullptr);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &nowSec);
    char tsStr[32]{};
    std::strftime(tsStr, sizeof(tsStr), "%Y%m%d_%H%M%S", &tmBuf);

    const std::string rootDir = GetCapturesRootDir();
    const std::string bundleDir = rootDir + "\\" + tsStr + "_" + tag + "_" + std::to_string(ticket);
    EnsureDirectoryTree(bundleDir);

    ID3D11Texture2D* leftSrc  = leftEyeTex  ? leftEyeTex  : fallbackTex;
    ID3D11Texture2D* rightSrc = rightEyeTex ? rightEyeTex : fallbackTex;

    const bool leftOk  = SaveTextureToPngFile(device, context, leftSrc,  bundleDir + "\\left_eye.png");
    const bool rightOk = SaveTextureToPngFile(device, context, rightSrc, bundleDir + "\\right_eye.png");

    // Write matching JSON snapshot (status + bones + last 60 ring frames)
    std::string statusJson, bonesJson, ringJson;
    {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        ++m_captureCount;
        m_lastCaptureDir = bundleDir;
        statusJson = BuildStatusJsonLocked();
        bonesJson  = BuildBonesJsonLocked();
        ringJson   = BuildRingJsonLocked(60);
    }

    bool jsonOk = false;
    {
        std::ofstream ofs(bundleDir + "\\snapshot.json", std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs << "{\"tag\":\"" << JsonEscape(tag)
                << "\",\"leftEyeSaved\":" << (leftOk ? "true" : "false")
                << ",\"rightEyeSaved\":" << (rightOk ? "true" : "false")
                << ",\"status\":" << statusJson
                << ",\"bones\":" << bonesJson
                << ",\"ring\":" << ringJson << "}\n";
            jsonOk = ofs.good();
        }
    }

    const bool overallOk = jsonOk && (leftOk || rightOk);
    bf1vr::Log("[VRTelemetryServer] Blackbox capture bundle saved -> " + bundleDir +
               " (left=" + std::to_string(leftOk ? 1 : 0) +
               ", right=" + std::to_string(rightOk ? 1 : 0) +
               ", json=" + std::to_string(jsonOk ? 1 : 0) + ")");

    {
        std::lock_guard<std::mutex> lock(m_captureMutex);
        m_completedCaptureTicket = ticket;
        m_completedCaptureOk = overallOk;
        m_completedCaptureDir = bundleDir;
        m_captureCv.notify_all();
    }
}

std::vector<RemoteActionRequest> VRTelemetryServer::ConsumeRemoteActions() {
    std::vector<RemoteActionRequest> out;
    std::lock_guard<std::mutex> lock(m_actionMutex);
    while (!m_pendingActions.empty()) {
        out.push_back(m_pendingActions.front());
        m_pendingActions.pop_front();
    }
    return out;
}

std::string VRTelemetryServer::BuildStatusJsonLocked() const {
    const auto& s = m_latestSample;
    const auto& ws = s.weaponState;
    const auto& cfg = s.config;
    const float dtMs = std::clamp(s.dtSeconds * 1000.0f, 0.1f, 500.0f);
    const float fps = (dtMs > 0.01f) ? (1000.0f / dtMs) : 0.0f;

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4);
    oss << "{"
        << "\"ok\":true,"
        << "\"frameIndex\":" << s.frameIndex << ","
        << "\"perf\":{\"frameMs\":" << dtMs << ",\"fps\":" << fps
        << ",\"width\":" << s.renderWidth << ",\"height\":" << s.renderHeight << "},"
        << "\"xr\":{"
        << "\"running\":" << (s.xrRunning ? "true" : "false") << ","
        << "\"sessionState\":" << s.xrSessionState << ","
        << "\"focused\":" << (s.xrFocused ? "true" : "false") << ","
        << "\"viewMode\":\"" << (s.viewMode == 1 ? "DirectHMD" : "Cinema") << "\","
        << "\"leftProfile\":\"" << JsonEscape(s.leftInteractionProfile) << "\","
        << "\"rightProfile\":\"" << JsonEscape(s.rightInteractionProfile) << "\","
        << "\"hmdPos\":" << XrVec3ToJson(s.hmdPose.position) << ","
        << "\"leftHandPos\":" << XrVec3ToJson(s.leftHandPose.position) << ","
        << "\"rightHandPos\":" << XrVec3ToJson(s.rightHandPose.position)
        << "},"
        << "\"camera\":{"
        << "\"kind\":\"" << CameraKindName(ws.cameraKind) << "\","
        << "\"localEyeHeight\":" << ws.localEyeHeightMeters << ","
        << "\"vanillaHudHidden\":" << (ws.vanillaHudHidden ? "true" : "false")
        << "},"
        << "\"soldier\":{"
        << "\"valid\":" << (ws.validSoldier ? "true" : "false") << ","
        << "\"alive\":" << (ws.isAlive ? "true" : "false") << ","
        << "\"health\":" << ws.health << ","
        << "\"maxHealth\":" << ws.maxHealth << ","
        << "\"headWallFadeAlpha\":" << ws.headWallFadeAlpha
        << "},"
        << "\"weapon\":{"
        << "\"valid\":" << (ws.validWeapon ? "true" : "false") << ","
        << "\"rawWeaponClass\":" << ws.rawWeaponClass << ","
        << "\"animBaseSet\":" << ws.animBaseSet << ","
        << "\"isFirearm\":" << (ws.isFirearmWeapon ? "true" : "false") << ","
        << "\"isOneHanded\":" << (ws.isOneHandedWeapon ? "true" : "false") << ","
        << "\"isReloading\":" << (ws.isReloadingOrForcedAnim ? "true" : "false") << ","
        << "\"ammoInMag\":" << ws.ammoInMag << ","
        << "\"ammoMagCapacity\":" << ws.ammoMagCapacity << ","
        << "\"ammoReserve\":" << ws.ammoReserve << ","
        << "\"reticleHit\":" << (ws.hasReticleHit ? "true" : "false") << ","
        << "\"reticleHitDistance\":" << ws.reticleHitDistance << ","
        << "\"barrelBlocked\":" << (ws.barrelBlockedByWall ? "true" : "false") << ","
        << "\"barrelPushback\":" << ws.barrelWallPushbackMeters
        << "},"
        << "\"subsystems\":{"
        << "\"torsoHiddenActive\":" << (ws.torsoHiddenActive ? "true" : "false") << ","
        << "\"armIkActive\":" << (ws.armIkActive ? "true" : "false") << ","
        << "\"weaponBoneOverrideActive\":" << (ws.weaponBoneOverrideActive ? "true" : "false") << ","
        << "\"nativeBorderInputActive\":" << (ws.nativeBorderInputActive ? "true" : "false") << ","
        << "\"rayCasterActive\":" << (ws.rayCasterActive ? "true" : "false") << ","
        << "\"ikCrossfadeAlpha\":" << ws.ikCrossfadeAlpha << ","
        << "\"nativeInputTicks\":" << ws.nativeInputTicks << ","
        << "\"nativePulseCount\":" << ws.nativePulseCount << ","
        << "\"skeletonHookTicks\":" << ws.skeletonHookTicks << ","
        << "\"solFovHookHits\":" << ws.solFovHookHits << ","
        << "\"swcHookTicks\":" << ws.swcHookTicks
        << "},"
        << "\"input\":{"
        << "\"mode\":\"" << (ws.nativeBorderInputActive ? "NATIVE" : "SCANCODE_4FRAME") << "\","
        << "\"twoHanded\":" << (s.inputOutput.foregrip.isTwoHandedGripping ? "true" : "false") << ","
        << "\"virtualGunstock\":" << (s.inputOutput.virtualGunstockActive ? "true" : "false") << ","
        << "\"engineSecondaryUse\":" << (s.inputOutput.engineSecondaryUseHeld ? "true" : "false") << ","
        << "\"foregripHintRing\":" << (s.inputOutput.foregrip.showProximityHintRing ? "true" : "false") << ","
        << "\"physicalCrouch\":" << (s.inputOutput.isPhysicalCrouching ? "true" : "false") << ","
        << "\"bodyZone\":" << static_cast<int>(s.inputOutput.currentRightHandZone) << ","
        << "\"liveButtonBits\":" << s.liveButtonBits << ","
        << "\"scancodePulsesEmitted\":" << s.scancodePulsesEmitted << ","
        << "\"lastAction\":\"" << JsonEscape(s.lastActionName) << "\""
        << "},"
        << "\"config\":{"
        << "\"enableComfortVignette\":" << (cfg.enableComfortVignette ? "true" : "false") << ","
        << "\"comfortVignetteInnerRadius\":" << cfg.comfortVignetteInnerRadius << ","
        << "\"comfortVignetteOuterRadius\":" << cfg.comfortVignetteOuterRadius << ","
        << "\"enableDynamic3DReticle\":" << (cfg.enableDynamic3DReticle ? "true" : "false") << ","
        << "\"immersiveMode\":" << (cfg.immersiveMode ? "true" : "false") << ","
        << "\"resolutionScale\":" << cfg.resolutionScale << ","
        << "\"snapTurnDegrees\":" << cfg.snapTurnDegrees << ","
        << "\"autoSprintStickThreshold\":" << cfg.autoSprintStickThreshold << ","
        << "\"physicalCrouchDropMeters\":" << cfg.physicalCrouchDropMeters << ","
        << "\"foregripSnapRadiusMeters\":" << cfg.foregripSnapRadiusMeters << ","
        << "\"foregripReleaseRadiusMeters\":" << cfg.foregripReleaseRadiusMeters << ","
        << "\"foregripHintRadiusMeters\":" << cfg.foregripHintRadiusMeters << ","
        << "\"hapticsStrength\":" << cfg.hapticsStrength << ","
        << "\"weaponAimPitchOffsetDeg\":" << cfg.weaponAimPitchOffsetDeg << ","
        << "\"weaponAimYawOffsetDeg\":" << cfg.weaponAimYawOffsetDeg << ","
        << "\"weaponAimRollOffsetDeg\":" << cfg.weaponAimRollOffsetDeg << ","
        << "\"weaponPosOffsetRight\":" << cfg.weaponPosOffsetRight << ","
        << "\"weaponPosOffsetUp\":" << cfg.weaponPosOffsetUp << ","
        << "\"weaponPosOffsetForward\":" << cfg.weaponPosOffsetForward << ","
        << "\"hide1pTorsoMesh\":" << (cfg.hide1pTorsoMesh ? "true" : "false") << ","
        << "\"enable1pArmIk\":" << (cfg.enable1pArmIk ? "true" : "false") << ","
        << "\"showInHmdDebugPanel\":" << (cfg.showInHmdDebugPanel ? "true" : "false") << ","
        << "\"oneHandedWeightDamping\":" << cfg.oneHandedWeightDamping << ","
        << "\"virtualGunstockStrength\":" << cfg.virtualGunstockStrength << ","
        << "\"mountedWeaponPitchOffsetDeg\":" << cfg.mountedWeaponPitchOffsetDeg << ","
        << "\"turretStickSensitivity\":" << cfg.turretStickSensitivity << ","
        << "\"chestGrenadePullDistanceMeters\":" << cfg.chestGrenadePullDistanceMeters << ","
        << "\"tripodTwoHandSmoothHz\":" << cfg.tripodTwoHandSmoothHz << ","
        << "\"cinemaFollowYawThresholdDeg\":" << cfg.cinemaFollowYawThresholdDeg << ","
        << "\"cinemaFollowPitchThresholdDeg\":" << cfg.cinemaFollowPitchThresholdDeg
        << "},"
        << "\"captures\":{\"count\":" << m_captureCount
        << ",\"lastDir\":\"" << JsonEscape(m_lastCaptureDir) << "\"}"
        << "}";
    return oss.str();
}

std::string VRTelemetryServer::BuildBonesJsonLocked() const {
    const auto& bt = m_latestSample.weaponState.boneTelemetry;
    std::ostringstream oss;
    oss << "{"
        << "\"ok\":true,"
        << "\"valid\":" << (bt.valid ? "true" : "false") << ","
        << "\"skeletonBoneCount\":" << bt.skeletonBoneCount << ","
        << "\"hiddenTorsoBoneCount\":" << bt.hiddenTorsoBoneCount << ","
        << "\"overriddenWeaponBoneCount\":" << bt.overriddenWeaponBoneCount << ","
        << "\"torsoHiddenActive\":" << (m_latestSample.weaponState.torsoHiddenActive ? "true" : "false") << ","
        << "\"armIkActive\":" << (m_latestSample.weaponState.armIkActive ? "true" : "false") << ","
        << "\"weaponBoneOverrideActive\":" << (m_latestSample.weaponState.weaponBoneOverrideActive ? "true" : "false") << ","
        << "\"bones\":{"
        << "\"Head\":"          << Vec3ToJson(bt.head) << ","
        << "\"LeftShoulder\":"  << Vec3ToJson(bt.leftShoulder) << ","
        << "\"LeftElbow\":"     << Vec3ToJson(bt.leftElbow) << ","
        << "\"LeftHand\":"      << Vec3ToJson(bt.leftHand) << ","
        << "\"RightShoulder\":" << Vec3ToJson(bt.rightShoulder) << ","
        << "\"RightElbow\":"    << Vec3ToJson(bt.rightElbow) << ","
        << "\"RightHand\":"     << Vec3ToJson(bt.rightHand) << ","
        << "\"WeaponRoot\":"    << Vec3ToJson(bt.weaponRoot) << ","
        << "\"Muzzle\":"        << Vec3ToJson(bt.muzzle)
        << "}}";
    return oss.str();
}

std::string VRTelemetryServer::BuildRingJsonLocked(size_t requestedCount) const {
    const size_t n = (std::min)(requestedCount, m_ringCount);
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    oss << "{\"ok\":true,\"capacity\":" << kTelemetryRingCapacity
        << ",\"available\":" << m_ringCount
        << ",\"returned\":" << n << ",\"frames\":[";

    if (n > 0 && !m_ring.empty()) {
        const size_t cap = m_ring.size();
        const size_t start = (m_ringWritePos + cap - n) % cap;
        for (size_t i = 0; i < n; ++i) {
            const TelemetryRingEntry& e = m_ring[(start + i) % cap];
            if (i > 0) oss << ",";
            oss << "{"
                << "\"f\":" << e.frameIndex
                << ",\"dt\":" << e.dtMs
                << ",\"xr\":" << e.xrSessionState
                << ",\"foc\":" << (e.xrFocused ? 1 : 0)
                << ",\"vm\":" << e.viewMode
                << ",\"cam\":" << e.cameraKind
                << ",\"btn\":" << e.liveButtonBits
                << ",\"ls\":[" << e.leftStickX << "," << e.leftStickY << "]"
                << ",\"rs\":[" << e.rightStickX << "," << e.rightStickY << "]"
                << ",\"lt\":" << e.leftTrigger << ",\"lg\":" << e.leftGrip
                << ",\"rt\":" << e.rightTrigger << ",\"rg\":" << e.rightGrip
                << ",\"bz\":" << static_cast<int>(e.bodyZone)
                << ",\"2h\":" << (e.isTwoHanded ? 1 : 0)
                << ",\"fire\":" << (e.isFiring ? 1 : 0)
                << ",\"nat\":" << (e.nativeInputActive ? 1 : 0)
                << ",\"hp\":" << e.health
                << ",\"mag\":" << e.ammoInMag
                << ",\"res\":" << e.ammoReserve
                << ",\"act\":\"" << JsonEscape(e.lastAction) << "\""
                << "}";
        }
    }
    oss << "]}";
    return oss.str();
}

std::string VRTelemetryServer::HandleJsonCommand(const std::string& requestLine) {
    std::string cmd;
    if (!ExtractJsonField(requestLine, "cmd", cmd)) {
        return "{\"ok\":false,\"error\":\"missing_cmd\"}";
    }
    cmd = ToLowerAscii(cmd);

    if (cmd == "status") {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        return BuildStatusJsonLocked();
    }

    if (cmd == "bones") {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        return BuildBonesJsonLocked();
    }

    if (cmd == "1p-dump" || cmd == "1pdump") {
        return bf1::FrostbiteWeaponBridge::Instance().Capture1pDeepDumpJson();
    }

    if (cmd == "ring") {
        size_t count = 60;
        std::string countStr;
        if (ExtractJsonField(requestLine, "count", countStr)) {
            try {
                const long parsed = std::stol(countStr);
                count = static_cast<size_t>(std::clamp<long>(parsed, 1, static_cast<long>(kTelemetryRingCapacity)));
            } catch (...) {}
        }
        std::lock_guard<std::mutex> lock(m_dataMutex);
        return BuildRingJsonLocked(count);
    }

    if (cmd == "set") {
        std::string key, val;
        if (!ExtractJsonField(requestLine, "key", key) || !ExtractJsonField(requestLine, "value", val)) {
            return "{\"ok\":false,\"error\":\"missing_key_or_value\"}";
        }
        if (!m_configStore) {
            return "{\"ok\":false,\"error\":\"config_store_unavailable\"}";
        }
        VRConfig cfg = m_configStore->GetSnapshot();
        if (!cfg.SetKeyValue(key, val)) {
            return "{\"ok\":false,\"error\":\"unknown_or_invalid_config_key\",\"key\":\"" + JsonEscape(key) + "\"}";
        }
        m_configStore->Update(cfg, false);
        {
            std::lock_guard<std::mutex> lock(m_dataMutex);
            m_latestSample.config = cfg;
        }
        bf1vr::Log("[VRTelemetryServer] Live hot-tuned config: " + key + " = " + val);
        return "{\"ok\":true,\"key\":\"" + JsonEscape(key) + "\",\"value\":\"" + JsonEscape(val) + "\",\"saved\":false}";
    }

    if (cmd == "save") {
        if (!m_configStore) {
            return "{\"ok\":false,\"error\":\"config_store_unavailable\"}";
        }
        VRConfig cfg = m_configStore->GetSnapshot();
        m_configStore->Update(cfg, true);
        bf1vr::Log("[VRTelemetryServer] Persisted live VRConfig to bf1vr.ini via telemetry save.");
        return "{\"ok\":true,\"saved\":true}";
    }

    if (cmd == "action") {
        std::string name;
        if (!ExtractJsonField(requestLine, "name", name)) {
            return "{\"ok\":false,\"error\":\"missing_action_name\"}";
        }
        RemoteActionRequest req{};
        if (!ParseRemoteActionName(name, req)) {
            return "{\"ok\":false,\"error\":\"unknown_action\",\"name\":\"" + JsonEscape(name) + "\"}";
        }
        {
            std::lock_guard<std::mutex> lock(m_actionMutex);
            if (m_pendingActions.size() < 32) {
                m_pendingActions.push_back(req);
            }
        }
        bf1vr::Log("[VRTelemetryServer] Queued remote action: " + req.name);
        return "{\"ok\":true,\"queued\":\"" + JsonEscape(req.name) + "\"}";
    }

    if (cmd == "capture") {
        std::string tag = "probe";
        ExtractJsonField(requestLine, "tag", tag);
        const uint64_t ticket = RequestBlackboxCapture(tag);

        std::unique_lock<std::mutex> lock(m_captureMutex);
        const bool finished = m_captureCv.wait_for(
            lock, std::chrono::milliseconds(1500),
            [&]() { return !m_running.load(std::memory_order_relaxed) || m_completedCaptureTicket >= ticket; });
        if (finished && m_completedCaptureTicket >= ticket) {
            return "{\"ok\":" + std::string(m_completedCaptureOk ? "true" : "false") +
                   ",\"dir\":\"" + JsonEscape(m_completedCaptureDir) + "\"}";
        }
        return "{\"ok\":true,\"pending\":true,\"ticket\":" + std::to_string(ticket) + "}";
    }

    return "{\"ok\":false,\"error\":\"unknown_cmd\",\"cmd\":\"" + JsonEscape(cmd) + "\"}";
}

void VRTelemetryServer::PipeServerThreadMain() {
    while (m_running.load(std::memory_order_relaxed)) {
        HANDLE hPipe = CreateNamedPipeW(
            kTelemetryPipeName,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            4,
            65536,
            8192,
            0,
            nullptr);
        if (hPipe == INVALID_HANDLE_VALUE) {
            WaitForSingleObject(m_stopEvent, 200);
            continue;
        }

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool connected = false;
        if (ConnectNamedPipe(hPipe, &ov)) {
            connected = true;
        } else {
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = { m_stopEvent, ov.hEvent };
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0 + 1) {
                    DWORD dummy = 0;
                    connected = (GetOverlappedResult(hPipe, &ov, &dummy, FALSE) != FALSE);
                } else {
                    CancelIoEx(hPipe, &ov);
                }
            }
        }

        if (connected && m_running.load(std::memory_order_relaxed)) {
            std::string reqBuf;
            char chunk[1024]{};
            while (m_running.load(std::memory_order_relaxed) && reqBuf.size() < 8192) {
                ResetEvent(ov.hEvent);
                DWORD bytesRead = 0;
                BOOL ok = ReadFile(hPipe, chunk, sizeof(chunk), &bytesRead, &ov);
                if (!ok) {
                    if (GetLastError() == ERROR_IO_PENDING) {
                        HANDLE waits[2] = { m_stopEvent, ov.hEvent };
                        if (WaitForMultipleObjects(2, waits, FALSE, 500) == WAIT_OBJECT_0 + 1) {
                            ok = GetOverlappedResult(hPipe, &ov, &bytesRead, FALSE);
                        } else {
                            CancelIoEx(hPipe, &ov);
                            break;
                        }
                    } else {
                        break;
                    }
                }
                if (!ok || bytesRead == 0) break;
                reqBuf.append(chunk, bytesRead);
                if (reqBuf.find('\n') != std::string::npos) break;
            }

            if (!reqBuf.empty()) {
                const size_t nl = reqBuf.find('\n');
                if (nl != std::string::npos) reqBuf.resize(nl);
                while (!reqBuf.empty() && (reqBuf.back() == '\r' || reqBuf.back() == ' ')) reqBuf.pop_back();

                const std::string reply = HandleJsonCommand(reqBuf) + "\n";
                ResetEvent(ov.hEvent);
                DWORD written = 0;
                if (!WriteFile(hPipe, reply.data(), static_cast<DWORD>(reply.size()), &written, &ov) &&
                    GetLastError() == ERROR_IO_PENDING)
                {
                    HANDLE waits[2] = { m_stopEvent, ov.hEvent };
                    if (WaitForMultipleObjects(2, waits, FALSE, 500) == WAIT_OBJECT_0 + 1) {
                        GetOverlappedResult(hPipe, &ov, &written, FALSE);
                    } else {
                        CancelIoEx(hPipe, &ov);
                    }
                }
                FlushFileBuffers(hPipe);
            }
            DisconnectNamedPipe(hPipe);
        }

        if (ov.hEvent) CloseHandle(ov.hEvent);
        CloseHandle(hPipe);
    }
}

} // namespace bf1vr::telemetry
