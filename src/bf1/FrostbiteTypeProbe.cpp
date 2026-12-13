#include "FrostbiteTypeProbe.hpp"
#include "FrostbiteWeaponBridge.hpp"
#include "../module/Logger.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace bf1vr::bf1 {

namespace {

std::atomic<uintptr_t> g_cachedWorldRenderSettings{ 0 };
std::atomic<uintptr_t> g_cachedUISettings{ 0 };
std::atomic<uintptr_t> g_cachedUISettingsVTable{ 0 };

std::mutex g_vtableCacheMutex;
std::unordered_map<std::string, uintptr_t> g_resolvedVTables;

constexpr uintptr_t kRvaWorldRenderSettingsVTable = 0x2C17EA8;
constexpr uintptr_t kRvaGameRendererSingleton     = 0x39E6D08;
constexpr uintptr_t kRvaCamViewMgrPtr             = 0x3803338;
constexpr uintptr_t kRvaCamViewMgrVTable          = 0x2B09938;

struct SectionRange {
    char name[9]{};
    uintptr_t base = 0;
    size_t size = 0;
    uint32_t characteristics = 0;
};

struct CachedImageLayout {
    bool initialized = false;
    uintptr_t imgBase = 0;
    size_t imgSize = 0;
    SectionRange rdataSec{};
    bool hasRdata = false;
    std::vector<SectionRange> execSecs;
};

std::mutex g_layoutMutex;
CachedImageLayout g_imgLayout{};

struct TargetClassSpec {
    const char* name;
    uintptr_t expectedInfoRva;
    size_t instanceSize;
    bool dumpVtableMethods;
};

struct ResolvedClassInfo {
    const TargetClassSpec* spec = nullptr;
    uintptr_t infoDataVa = 0;
    uintptr_t typeInfoVa = 0;
    uintptr_t getTypeFuncVa = 0;
    uintptr_t vtableVa = 0;
};

bool FastSafeRead(uintptr_t addr, void* outBuf, size_t len) noexcept {
    if (addr < 0x10000 || addr > 0x00007FFFFFFE0000ULL) {
        return false;
    }
    __try {
        std::memcpy(outBuf, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeRead(uintptr_t addr, void* outBuf, size_t len) {
    if (addr < 0x10000 || addr >= 0x00007FFFFFFE0000ULL) {
        return false;
    }
    SIZE_T readBytes = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), outBuf, len, &readBytes) &&
           (readBytes == len);
}

bool ReadAsciiStringFast(uintptr_t addr, std::string& outStr, size_t maxLen = 96) {
    char buf[97]{};
    size_t toRead = (std::min)(maxLen, sizeof(buf) - 1);
    if (!FastSafeRead(addr, buf, toRead)) {
        // 回退至逐字节安全读取，避免字符串尾部临近页面边界导致整块读取失败
        size_t len = 0;
        while (len < toRead) {
            char ch = 0;
            if (!FastSafeRead(addr + len, &ch, 1)) return false;
            if (ch == '\0') {
                if (len == 0) return false;
                outStr.assign(buf, len);
                return true;
            }
            unsigned char uc = static_cast<unsigned char>(ch);
            if (uc < 32 || uc >= 127) return false;
            buf[len++] = ch;
        }
        return false;
    }
    buf[toRead] = '\0';
    size_t len = 0;
    while (len < toRead && buf[len] != '\0') {
        unsigned char c = static_cast<unsigned char>(buf[len]);
        if (c < 32 || c >= 127) return false;
        ++len;
    }
    if (len == 0 || len == toRead) return false;
    outStr.assign(buf, len);
    return true;
}

bool ReadAsciiString(uintptr_t addr, std::string& outStr, size_t maxLen = 96) {
    char buf[97]{};
    size_t toRead = (std::min)(maxLen, sizeof(buf) - 1);
    SIZE_T readBytes = 0;
    if (addr < 0x10000 || addr >= 0x00007FFFFFFE0000ULL) return false;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), buf, toRead, &readBytes) || readBytes == 0) {
        return false;
    }
    buf[readBytes] = '\0';
    size_t len = 0;
    while (len < readBytes && buf[len] != '\0') {
        unsigned char c = static_cast<unsigned char>(buf[len]);
        if (c < 32 || c >= 127) return false;
        ++len;
    }
    if (len == 0 || len == toRead) return false;
    outStr.assign(buf, len);
    return true;
}

std::string HexRva(uintptr_t va, uintptr_t imgBase, size_t imgSize) {
    std::stringstream ss;
    ss << "0x" << std::hex << std::uppercase << va;
    if (va >= imgBase && va < imgBase + imgSize) {
        ss << " (bf1.exe+0x" << (va - imgBase) << ")";
    }
    return ss.str();
}

void CollectImageSections(uintptr_t imgBase, size_t& outImgSize, std::vector<SectionRange>& outSecs) {
    outSecs.clear();
    outImgSize = 0;
    IMAGE_DOS_HEADER dos{};
    if (!SafeRead(imgBase, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return;

    IMAGE_NT_HEADERS64 nt{};
    if (!SafeRead(imgBase + dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) return;

    outImgSize = nt.OptionalHeader.SizeOfImage;
    uintptr_t secHdrAddr = imgBase + dos.e_lfanew + FIELD_OFFSET(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    for (WORD i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh{};
        if (!SafeRead(secHdrAddr + i * sizeof(IMAGE_SECTION_HEADER), &sh, sizeof(sh))) break;
        SectionRange sr{};
        std::memcpy(sr.name, sh.Name, 8);
        sr.name[8] = '\0';
        sr.base = imgBase + sh.VirtualAddress;
        sr.size = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
        sr.characteristics = sh.Characteristics;
        outSecs.push_back(sr);
    }
}

bool EnsureImageLayoutCached(CachedImageLayout& outCopy) {
    std::lock_guard<std::mutex> lock(g_layoutMutex);
    if (!g_imgLayout.initialized) {
        HMODULE hExe = GetModuleHandleW(nullptr);
        if (!hExe) return false;
        g_imgLayout.imgBase = reinterpret_cast<uintptr_t>(hExe);
        std::vector<SectionRange> secs;
        CollectImageSections(g_imgLayout.imgBase, g_imgLayout.imgSize, secs);
        if (secs.empty()) return false;
        for (const auto& s : secs) {
            if ((s.characteristics & IMAGE_SCN_MEM_EXECUTE) && s.size >= 4096) {
                g_imgLayout.execSecs.push_back(s);
            }
            if (std::strcmp(s.name, ".rdata") == 0) {
                g_imgLayout.rdataSec = s;
                g_imgLayout.hasRdata = true;
            }
        }
        g_imgLayout.initialized = !g_imgLayout.execSecs.empty();
    }
    if (!g_imgLayout.initialized) return false;
    outCopy = g_imgLayout;
    return true;
}

bool IsInExecSections(uintptr_t va, const std::vector<SectionRange>& execSecs) {
    for (const auto& es : execSecs) {
        if (va >= es.base && va < es.base + es.size) {
            return true;
        }
    }
    return false;
}

// 解析虚表首项 getType() 函数（自动穿透 .link -> .xcode 的多层 E9/EB 跳转跳板及对齐 NOP），返回其引用的 TypeInfo* VA
uintptr_t TryResolveGetTypeTarget(uintptr_t fnVa, const std::vector<SectionRange>& execSecs, bool fastRead = false) {
    uintptr_t cur = fnVa;
    for (int hop = 0; hop < 4; ++hop) {
        if (!IsInExecSections(cur, execSecs)) return 0;
        uint8_t p[36]{};
        bool ok = fastRead ? FastSafeRead(cur, p, sizeof(p)) : SafeRead(cur, p, sizeof(p));
        if (!ok) return 0;

        size_t pos = 0;
        bool jumped = false;
        while (pos + 8 <= sizeof(p)) {
            uint8_t b0 = p[pos];
            if (b0 == 0x90 || b0 == 0x66 || b0 == 0x2E) {
                ++pos;
                continue;
            }
            if (b0 == 0x0F && p[pos + 1] == 0x1F) { // multi-byte NOP (0F 1F /0)
                uint8_t modrm = p[pos + 2];
                uint8_t mod = (modrm >> 6) & 3;
                uint8_t rm = modrm & 7;
                size_t len = 3 + ((mod != 3 && rm == 4) ? 1 : 0) + (mod == 1 ? 1 : (mod == 2 ? 4 : 0));
                pos += len;
                continue;
            }
            if (b0 == 0xE9) { // jmp rel32
                int32_t rel = *reinterpret_cast<const int32_t*>(p + pos + 1);
                cur = (cur + pos) + 5 + static_cast<intptr_t>(rel);
                jumped = true;
                break;
            }
            if (b0 == 0xEB) { // jmp rel8
                int8_t rel = *reinterpret_cast<const int8_t*>(p + pos + 1);
                cur = (cur + pos) + 2 + static_cast<intptr_t>(rel);
                jumped = true;
                break;
            }
            // lea rax, [rip + disp32]: 48 8D 05 xx xx xx xx
            if (b0 == 0x48 && p[pos + 1] == 0x8D && p[pos + 2] == 0x05) {
                int32_t disp = *reinterpret_cast<const int32_t*>(p + pos + 3);
                uintptr_t targetTi = (cur + pos) + 7 + static_cast<intptr_t>(disp);
                uint8_t nextOp = p[pos + 7];
                if (nextOp == 0xC3 || nextOp == 0xE9 || nextOp == 0xEB) {
                    return targetTi;
                }
            }
            break;
        }
        if (!jumped) break;
    }
    return 0;
}

void LogSettingsInstance(const char* className, uintptr_t instVa, uintptr_t imgBase, size_t imgSize) {
    std::stringstream ss;
    ss << "  [Settings Live] " << className << " @ " << HexRva(instVa, imgBase, imgSize);

    if (std::strcmp(className, "Dx11DisplaySettings") == 0) {
        uint8_t raw[0x138]{};
        if (SafeRead(instVa, raw, sizeof(raw))) {
            uint32_t fsH = *reinterpret_cast<uint32_t*>(raw + 0x24);
            uint32_t fsW = *reinterpret_cast<uint32_t*>(raw + 0x28);
            int32_t presentInt = *reinterpret_cast<int32_t*>(raw + 0x34);
            float stereoDepth = *reinterpret_cast<float*>(raw + 0x60);
            float stereoConv = *reinterpret_cast<float*>(raw + 0x64);
            float stereoSep = *reinterpret_cast<float*>(raw + 0x68);
            uint8_t stereoEn = raw[0xB6];
            uint8_t splitEn = raw[0xB7];
            uint8_t vrEn = raw[0xB8];
            uint8_t rdocEn = raw[0x131];
            ss << " | Fullscreen=" << fsW << "x" << fsH
               << " PresentInterval=" << presentInt
               << " StereoEnable=" << int(stereoEn)
               << " StereoSplit=" << int(splitEn)
               << " StereoVrEnable=" << int(vrEn)
               << " Stereo(depth=" << stereoDepth << ", conv=" << stereoConv << ", sep=" << stereoSep << ")"
               << " RenderDoc=" << int(rdocEn);
        }
    } else if (std::strcmp(className, "GameRenderSettings") == 0) {
        uint8_t raw[0xF0]{};
        if (SafeRead(instVa, raw, sizeof(raw))) {
            float resScale = *reinterpret_cast<float*>(raw + 0x14);
            float nearPlane = *reinterpret_cast<float*>(raw + 0x28);
            float viewDist = *reinterpret_cast<float*>(raw + 0x2C);
            float forceFov = *reinterpret_cast<float*>(raw + 0x30);
            float fovMul = *reinterpret_cast<float*>(raw + 0x34);
            uint32_t splitViews = *reinterpret_cast<uint32_t*>(raw + 0x54);
            float forceFade = *reinterpret_cast<float*>(raw + 0x60);
            uint8_t renderEn = raw[0x9C];
            uint8_t jobEn = raw[0x9E];
            uint8_t buildSyncEn = raw[0x9F];
            uint8_t dx11En = raw[0xAB];
            uint8_t dx12En = raw[0xAC];
            uint8_t forceOrtho = raw[0xB8];
            uint8_t lockView = raw[0xD0];
            ss << " | ResScale=" << resScale
               << " NearPlane=" << nearPlane
               << " ViewDist=" << viewDist
               << " ForceFov=" << forceFov
               << " FovMul=" << fovMul
               << " SplitViews=" << splitViews
               << " ForceFade(+0x60)=" << forceFade
               << " Enable(+0x9C)=" << int(renderEn)
               << " JobEnable(+0x9E)=" << int(jobEn)
               << " BuildJobSync(+0x9F)=" << int(buildSyncEn)
               << " DX11=" << int(dx11En) << " DX12=" << int(dx12En)
               << " ForceOrtho(+0xB8)=" << int(forceOrtho)
               << " LockView=" << int(lockView);
        }
    } else if (std::strcmp(className, "WorldRenderSettings") == 0) {
        uint8_t raw[0x4C0]{};
        if (SafeRead(instVa, raw, sizeof(raw))) {
            uint8_t wrsEn = raw[0x17A];
            float reflCullFov = *reinterpret_cast<float*>(raw + 0x268);
            uint8_t smaaVelReproj = raw[0x44B];
            uint8_t vrLensDist = raw[0x456];
            uint8_t vrLateReproj = raw[0x457];
            ss << " | Enable(+0x17A)=" << int(wrsEn)
               << " PlanarReflCullFOV=" << reflCullFov
               << " SmaaVelocityReproj(+0x44B)=" << int(smaaVelReproj)
               << " VrHmdLensDistortion(+0x456)=" << int(vrLensDist)
               << " VrHmdLateReproj(+0x457)=" << int(vrLateReproj);
        }
    } else if (std::strcmp(className, "ClientSettings") == 0) {
        uint8_t raw[0x140]{};
        if (SafeRead(instVa, raw, sizeof(raw))) {
            uint32_t vrDevType = *reinterpret_cast<uint32_t*>(raw + 0x30);
            uint8_t sampleEveryFrame = raw[0x129];
            uint8_t decoupledRender = raw[0x13B];
            ss << " | VrDeviceType(+0x30)=" << vrDevType
               << " SampleInputEveryVisualFrame=" << int(sampleEveryFrame)
               << " DecoupledRenderUpdate=" << int(decoupledRender);
        }
    } else if (std::strcmp(className, "UISettings") == 0) {
        uint8_t raw[0x50]{};
        if (SafeRead(instVa, raw, sizeof(raw))) {
            uint8_t drawEn = raw[0x48];
            uint8_t jobsEn = raw[0x49];
            uint8_t xyTrans = raw[0x4A];
            ss << " | DrawEnable(+0x48)=" << int(drawEn)
               << " EnableJobs(+0x49)=" << int(jobsEn)
               << " UseXYUITranslationOffset(+0x4A)=" << int(xyTrans);
        }
    }

    bf1vr::Log(ss.str());
}

void ProbeEngineStringXrefs(
    const char* targetStr,
    const std::vector<uint8_t>& rdataBuf, uintptr_t rdataBase,
    const std::vector<SectionRange>& execSecs,
    uintptr_t imgBase, size_t imgSize)
{
    const size_t slen = std::strlen(targetStr);
    uintptr_t strVa = 0;
    for (size_t i = 0; i + slen + 1 <= rdataBuf.size(); ++i) {
        if (rdataBuf[i + slen] == 0 && std::memcmp(rdataBuf.data() + i, targetStr, slen) == 0) {
            if (i == 0 || rdataBuf[i - 1] == 0) {
                strVa = rdataBase + i;
                break;
            }
        }
    }
    if (!strVa) {
        bf1vr::Log(std::string("  [StringXref] Not found in .rdata: ") + targetStr);
        return;
    }

    int hits = 0;
    constexpr size_t kChunk = 1024 * 1024;
    std::vector<uint8_t> chunkBuf(kChunk + 16);
    for (const auto& es : execSecs) {
        for (size_t cOff = 0; cOff < es.size; cOff += kChunk) {
            size_t readLen = (std::min)(kChunk + 16, es.size - cOff);
            if (!SafeRead(es.base + cOff, chunkBuf.data(), readLen)) continue;
            size_t iterLimit = (std::min)(kChunk, readLen >= 7 ? readLen - 6 : 0);
            for (size_t i = 0; i < iterLimit; ++i) {
                uint8_t rex = chunkBuf[i];
                if ((rex != 0x48 && rex != 0x4C) || chunkBuf[i + 1] != 0x8D) continue;
                uint8_t modrm = chunkBuf[i + 2];
                if ((modrm & 0xC7) != 0x05) continue;

                int32_t disp = *reinterpret_cast<const int32_t*>(chunkBuf.data() + i + 3);
                uintptr_t hitRip = es.base + cOff + i;
                uintptr_t target = hitRip + 7 + static_cast<intptr_t>(disp);
                if (target != strVa) continue;

                DWORD64 imageBaseOut = 0;
                PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(hitRip, &imageBaseOut, nullptr);

                std::stringstream ss;
                ss << "  [StringXref] \"" << targetStr << "\" @ " << es.name
                   << " bf1.exe+0x" << std::hex << std::uppercase << (hitRip - imgBase);
                uintptr_t fnStart = hitRip > 128 ? hitRip - 128 : es.base;
                uintptr_t fnEnd = (std::min)(hitRip + 256, es.base + es.size);
                if (rf) {
                    fnStart = imgBase + rf->BeginAddress;
                    fnEnd = imgBase + rf->EndAddress;
                    ss << " | EnclosingFn: [bf1.exe+0x" << rf->BeginAddress << " .. +0x" << rf->EndAddress
                       << "] (size=" << std::dec << (rf->EndAddress - rf->BeginAddress) << " B)";
                }

                ss << " | GlobalsNearRef:";
                int gCount = 0;
                uintptr_t scanStart = (std::max)(fnStart, es.base);
                uintptr_t scanStop = (std::min)({ fnEnd, scanStart + 512, es.base + es.size });
                if (scanStop > scanStart + 7) {
                    std::vector<uint8_t> fnBytes(scanStop - scanStart);
                    if (SafeRead(scanStart, fnBytes.data(), fnBytes.size())) {
                        for (size_t k = 0; k + 7 <= fnBytes.size() && gCount < 8; ++k) {
                            if ((fnBytes[k] == 0x48 || fnBytes[k] == 0x4C) && fnBytes[k + 1] == 0x8B && (fnBytes[k + 2] & 0xC7) == 0x05) {
                                int32_t d2 = *reinterpret_cast<const int32_t*>(fnBytes.data() + k + 3);
                                uintptr_t gVa = scanStart + k + 7 + static_cast<intptr_t>(d2);
                                if (gVa >= imgBase && gVa < imgBase + imgSize) {
                                    uintptr_t gVal = 0;
                                    SafeRead(gVa, &gVal, sizeof(gVal));
                                    ss << " [+0x" << std::hex << (gVa - imgBase) << "]=0x" << gVal;
                                    ++gCount;
                                }
                            }
                        }
                    }
                }
                bf1vr::Log(ss.str());
                if (++hits >= 4) return;
            }
        }
    }
}

void DumpCameraInstance(const char* label, uintptr_t objVa, size_t dumpBytes) {
    std::vector<uint8_t> raw(dumpBytes, 0);
    if (!SafeRead(objVa, raw.data(), dumpBytes)) return;

    std::stringstream ss;
    uintptr_t vptr = *reinterpret_cast<const uintptr_t*>(raw.data());
    ss << "  [Live Camera Instance] " << label << " @ 0x" << std::hex << std::uppercase << objVa
       << " (vptr=0x" << vptr << ", dump=" << std::dec << dumpBytes << " B):\n";
    for (size_t off = 0; off + 16 <= dumpBytes; off += 16) {
        const uint64_t* q = reinterpret_cast<const uint64_t*>(raw.data() + off);
        const float* f = reinterpret_cast<const float*>(raw.data() + off);
        ss << "    [+0x" << std::setw(3) << std::setfill('0') << std::hex << off << "]: "
           << "0x" << std::setw(16) << q[0] << " 0x" << std::setw(16) << q[1]
           << " | flt: " << std::fixed << std::setprecision(3) << std::setfill(' ')
           << std::setw(9) << f[0] << " " << std::setw(9) << f[1] << " "
           << std::setw(9) << f[2] << " " << std::setw(9) << f[3] << "\n";
    }
    bf1vr::Log(ss.str());
}

void LogWeaponBridgeDiagnostics() {
    WeaponBridgeDiagnostics diag{};
    FrostbiteWeaponBridge::CaptureReadOnlyDiagnostics(diag);

    const char* camKindStr = "NoneOrMenu";
    switch (diag.camera.kind) {
    case ActiveCameraKind::InfantryFirstPerson:     camKindStr = "InfantryFirstPerson"; break;
    case ActiveCameraKind::VehicleOrTurret3D:       camKindStr = "VehicleOrTurret3D"; break;
    case ActiveCameraKind::ForcedCutsceneOrDeath3D: camKindStr = "ForcedCutsceneOrDeath3D"; break;
    default: break;
    }

    std::stringstream ss;
    ss << "  [WeaponBridge Diag] Camera=" << camKindStr
       << " ptr=0x" << std::hex << std::uppercase << diag.camera.activeCameraPtr
       << " vt=+0x" << diag.camera.activeCameraVTableRva
       << " info=+0x" << diag.camera.activeCameraInfoDataRva
       << " eyeH=" << std::dec << std::fixed << std::setprecision(3) << diag.camera.localEyeHeightMeters << "m"
       << " | UISettings=0x" << std::hex << diag.uiSettingsPtr
       << " DrawEnable=" << std::dec << int(diag.uiDrawEnableByte);
    bf1vr::Log(ss.str());

    std::stringstream ss2;
    ss2 << "  [WeaponBridge Diag] Context=0x" << std::hex << std::uppercase << diag.clientGameContextPtr
        << " PlayerMgr=0x" << diag.clientPlayerManagerPtr
        << " LocalPlayer=0x" << diag.localPlayerPtr
        << " Soldier=0x" << diag.localSoldierPtr
        << " HealthComp=0x" << diag.healthComponentPtr
        << " (" << std::dec << std::fixed << std::setprecision(1) << diag.health << "/" << diag.maxHealth << " HP)";
    bf1vr::Log(ss2.str());

    std::stringstream ss3;
    ss3 << "  [WeaponBridge Diag] WeaponsComp=0x" << std::hex << std::uppercase << diag.weaponsComponentPtr
        << " ActiveWeapon=0x" << diag.activeWeaponPtr
        << " WeaponFiring=0x" << diag.weaponFiringPtr
        << " WFD=0x" << diag.weaponFiringDataPtr
        << " FFD=0x" << diag.firingFunctionDataPtr
        << " SWD=0x" << diag.soldierWeaponDataPtr
        << " AimSim=0x" << diag.aimingSimulationPtr
        << " IKComp=0x" << diag.ikComponentPtr
        << " RayCaster=0x" << diag.physicsRayCasterPtr
        << " | Ammo=" << std::dec << diag.ammoInMag << "/" << diag.ammoReserve
        << " OneHanded=" << (diag.isOneHanded ? 1 : 0);
    bf1vr::Log(ss3.str());

    const WeaponBridgeState liveSt = FrostbiteWeaponBridge::Instance().GetLastState();
    std::stringstream ss4;
    ss4 << "  [WeaponBridge Wave2] torsoHidden=" << (liveSt.torsoHiddenActive ? 1 : 0)
        << "(" << liveSt.boneTelemetry.hiddenTorsoBoneCount << ")"
        << " armIk=" << (liveSt.armIkActive ? 1 : 0)
        << " wepBones=" << (liveSt.weaponBoneOverrideActive ? 1 : 0)
        << "(" << liveSt.boneTelemetry.overriddenWeaponBoneCount << ")"
        << " nativeBorderIn=" << (liveSt.nativeBorderInputActive ? 1 : 0)
        << "(ticks=" << liveSt.nativeInputTicks << ",pulses=" << liveSt.nativePulseCount << ")"
        << " rayActive=" << (liveSt.rayCasterActive ? 1 : 0)
        << " bones=" << liveSt.boneTelemetry.skeletonBoneCount
        << std::fixed << std::setprecision(2)
        << " | LHand=(" << liveSt.boneTelemetry.leftHand.x << "," << liveSt.boneTelemetry.leftHand.y << "," << liveSt.boneTelemetry.leftHand.z << ")"
        << " RHand=(" << liveSt.boneTelemetry.rightHand.x << "," << liveSt.boneTelemetry.rightHand.y << "," << liveSt.boneTelemetry.rightHand.z << ")";
    bf1vr::Log(ss4.str());
}

} // namespace

void FrostbiteTypeProbe::RunReadOnlySnapshot(const char* triggerReason, bool scanHeapCameras) {
    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return;
    const uintptr_t imgBase = reinterpret_cast<uintptr_t>(hExe);

    size_t imgSize = 0;
    std::vector<SectionRange> secs;
    CollectImageSections(imgBase, imgSize, secs);
    if (secs.empty()) {
        bf1vr::Log("[TypeProbe ERROR] Failed to parse PE sections from bf1.exe in memory.");
        return;
    }

    bf1vr::Log("======================================================================");
    bf1vr::Log(std::string("[FrostbiteTypeProbe] Starting zero-patch read-only snapshot (reason=") +
               (triggerReason ? triggerReason : "manual") + ")...");

    std::vector<SectionRange> execSecs;
    const SectionRange* rdataSec = nullptr;
    const SectionRange* dataSec = nullptr;
    const SectionRange* typeinfoSec = nullptr;

    for (const auto& s : secs) {
        if ((s.characteristics & IMAGE_SCN_MEM_EXECUTE) && s.size >= 4096) {
            execSecs.push_back(s);
        }
        if (std::strcmp(s.name, ".rdata") == 0) {
            rdataSec = &s;
        } else if (std::strcmp(s.name, ".code") == 0 || std::strcmp(s.name, ".data") == 0) {
            if (!dataSec || s.size > dataSec->size) dataSec = &s;
        } else if (std::strcmp(s.name, ".xtext") == 0 || std::strcmp(s.name, "typeinfo") == 0) {
            typeinfoSec = &s;
        }
    }

    if (execSecs.empty() || !rdataSec || !dataSec || !typeinfoSec) {
        bf1vr::Log("[TypeProbe ERROR] Required Frostbite sections missing.");
        return;
    }

    // 同步预热静态缓存供热路径 ResolveObjectInfoDataRva 使用
    {
        std::lock_guard<std::mutex> lock(g_layoutMutex);
        g_imgLayout.imgBase = imgBase;
        g_imgLayout.imgSize = imgSize;
        g_imgLayout.rdataSec = *rdataSec;
        g_imgLayout.hasRdata = true;
        g_imgLayout.execSecs = execSecs;
        g_imgLayout.initialized = true;
    }

    std::vector<uint8_t> rdataBuf(rdataSec->size);
    std::vector<uint8_t> dataBuf(dataSec->size);
    std::vector<uint8_t> tiBuf(typeinfoSec->size);

    if (!SafeRead(rdataSec->base, rdataBuf.data(), rdataBuf.size()) ||
        !SafeRead(dataSec->base, dataBuf.data(), dataBuf.size()) ||
        !SafeRead(typeinfoSec->base, tiBuf.data(), tiBuf.size()))
    {
        bf1vr::Log("[TypeProbe ERROR] Failed to snapshot data sections.");
        return;
    }

    static const TargetClassSpec kTargets[] = {
        { "BaseDisplaySettings",                               0x3E6B8F0, 0x00C0, false },
        { "Dx11DisplaySettings",                               0x3E6B9D0, 0x0138, false },
        { "GameRenderSettings",                                0x3E69188, 0x00F0, false },
        { "WorldRenderSettings",                               0x3E7CE20, 0x04C0, false },
        { "ClientSettings",                                    0x3E4A6D0, 0x0140, false },
        { "UISettings",                                        0x3E52210, 0x0050, false },
        { "Camera",                                            0x3E2CF38, 0x0150, true  },
        { "TargetCamera",                                      0x3E2CFE0, 0x0160, false },
        { "FPSCamera",                                         0x3E23BB8, 0x0190, true  },
        { "VeniceFPSCamera",                                   0x3EAF0A0, 0x01A0, true  },
        { "VehicleCamera",                                     0x3E29AB0, 0x0160, false },
        { "StaticCamera",                                      0x3E29D88, 0x0290, false },
        { "ChaseCamera",                                       0x3E23790, 0x0190, false },
        { "UavCamera",                                         0x3EAEF50, 0x01B0, false },
        { "AnimatedSoldierCamera",                             0x3EAF298, 0x0170, false },
        { "CameraTrackWithSceneCamera::CameraTrackCamera",     0x3E239C0, 0x0150, false },
        { "ClientSoldierCameraTrack::SoldierCameraTrackCamera",0x3E8C980, 0x0150, false },
        { "FreeCamera",                                        0x3E23B10, 0x0210, false },
        { "ClientCameraComponent",                             0x3E22810, 0x03E0, false },
        { "ClientSoldierCameraComponent",                      0x3E8BC90, 0x0350, false },
        { "VeniceClientSoldierCameraComponent",                0x3ECBBC0, 0x0350, true  },
        { "ClientSoldierEntity",                               0x3E890E8, 0x09E0, false },
        { "ClientSoldierHealthComponent",                      0x3E8BE50, 0x00E8, false },
        { "BFClientSoldierHealthComponent",                    0x3ECBB50, 0x0790, false },
        { "ClientSoldierWeaponsComponent",                     0x3E8AE98, 0x1370, true  },
        { "ClientSoldierWeapon",                               0x3E8AE60, 0x4AE8, false },
        { "ClientWeapon",                                      0x3F378E8, 0x0F00, false },
        { "ClientIKComponent",                                 0x3E2B290, 0x0048, false },
        { "ClientAntAnimatableEntity",                         0x3E262F0, 0x07F0, false },
        { "ClientRagdollComponent",                            0x3E8C048, 0x02B0, false },
        { "ClientBoneCollisionComponent",                      0x3E8BDA8, 0x0108, false },
        { "ClientSoldierBodyComponent",                        0x3E8BF68, 0x0190, false },
        { "SkeletonAsset",                                     0x3E164D8, 0x0068, false },
        { "ClientVehicleEntity",                               0x3E23178, 0x0570, false },
        { "PhysicsManager",                                    0x3E665F0, 0x0038, false },
    };

    std::vector<ResolvedClassInfo> resolved;
    resolved.reserve(sizeof(kTargets) / sizeof(kTargets[0]));
    std::unordered_map<uintptr_t, size_t> tiToIdx;

    for (size_t idx = 0; idx < sizeof(kTargets) / sizeof(kTargets[0]); ++idx) {
        const auto& spec = kTargets[idx];
        ResolvedClassInfo rc{};
        rc.spec = &spec;

        uintptr_t candidateVa = imgBase + spec.expectedInfoRva;
        uintptr_t namePtr = 0;
        std::string nm;
        if (SafeRead(candidateVa, &namePtr, sizeof(namePtr)) && ReadAsciiString(namePtr, nm) && nm == spec.name) {
            rc.infoDataVa = candidateVa;
        } else {
            for (size_t off = 0; off + 32 <= tiBuf.size(); off += 8) {
                uintptr_t pName = *reinterpret_cast<const uintptr_t*>(tiBuf.data() + off);
                if (pName >= rdataSec->base && pName < rdataSec->base + rdataSec->size) {
                    size_t rOff = pName - rdataSec->base;
                    size_t slen = std::strlen(spec.name);
                    if (rOff + slen + 1 <= rdataBuf.size() &&
                        rdataBuf[rOff + slen] == 0 &&
                        std::memcmp(rdataBuf.data() + rOff, spec.name, slen) == 0)
                    {
                        rc.infoDataVa = typeinfoSec->base + off;
                        break;
                    }
                }
            }
        }

        if (rc.infoDataVa) {
            auto findPtrIn = [&](const std::vector<uint8_t>& buf, uintptr_t base) -> uintptr_t {
                for (size_t off = 0; off + 8 <= buf.size(); off += 8) {
                    if (*reinterpret_cast<const uintptr_t*>(buf.data() + off) == rc.infoDataVa) {
                        return base + off;
                    }
                }
                return 0;
            };
            rc.typeInfoVa = findPtrIn(tiBuf, typeinfoSec->base);
            if (!rc.typeInfoVa) {
                rc.typeInfoVa = findPtrIn(dataBuf, dataSec->base);
            }
            if (rc.typeInfoVa) {
                tiToIdx[rc.typeInfoVa] = idx;
            }
        }

        resolved.push_back(rc);
    }

    // 单遍扫描 .rdata (11.46 MB)，穿透 .link -> .xcode E9 跳板直接匹配所有主虚函数表
    for (size_t off = 0; off + 16 <= rdataBuf.size(); off += 8) {
        uintptr_t fn0 = *reinterpret_cast<const uintptr_t*>(rdataBuf.data() + off);
        if (!IsInExecSections(fn0, execSecs)) continue;
        uintptr_t fn1 = *reinterpret_cast<const uintptr_t*>(rdataBuf.data() + off + 8);
        if (!IsInExecSections(fn1, execSecs)) continue;

        uintptr_t targetTi = TryResolveGetTypeTarget(fn0, execSecs, false);
        if (!targetTi) continue;

        auto it = tiToIdx.find(targetTi);
        if (it != tiToIdx.end()) {
            auto& rc = resolved[it->second];
            if (rc.vtableVa == 0) {
                rc.getTypeFuncVa = fn0;
                rc.vtableVa = rdataSec->base + off;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_vtableCacheMutex);
        for (const auto& rc : resolved) {
            if (rc.vtableVa) {
                g_resolvedVTables[rc.spec->name] = rc.vtableVa;
            }
        }
    }

    for (const auto& rc : resolved) {
        std::stringstream ss;
        ss << "  [Class] " << std::left << std::setw(50) << rc.spec->name
           << " InfoData=+0x" << std::hex << std::uppercase << (rc.infoDataVa ? rc.infoDataVa - imgBase : 0)
           << " TypeInfo=" << (rc.typeInfoVa ? "+0x" : "0x") << (rc.typeInfoVa ? rc.typeInfoVa - imgBase : 0)
           << " getType=" << (rc.getTypeFuncVa ? "+0x" : "0x") << (rc.getTypeFuncVa ? rc.getTypeFuncVa - imgBase : 0)
           << " VTable=" << (rc.vtableVa ? "+0x" : "0x") << (rc.vtableVa ? rc.vtableVa - imgBase : 0);
        bf1vr::Log(ss.str());

        if (rc.vtableVa && rc.spec->dumpVtableMethods) {
            std::stringstream vs;
            vs << "    -> VTable[0..15] RVAs:";
            size_t rOff = rc.vtableVa - rdataSec->base;
            for (int m = 0; m < 16 && rOff + (m + 1) * 8 <= rdataBuf.size(); ++m) {
                uintptr_t mVa = *reinterpret_cast<const uintptr_t*>(rdataBuf.data() + rOff + m * 8);
                if (!IsInExecSections(mVa, execSecs)) break;
                vs << " [" << std::dec << m << "]=+0x" << std::hex << std::uppercase << (mVa - imgBase);
            }
            bf1vr::Log(vs.str());
        }
    }

    bf1vr::Log("[FrostbiteTypeProbe] Scanning decrypted code (.link + .xcode) xrefs for core render modules...");
    ProbeEngineStringXrefs("GameRenderer::drawSystemModules", rdataBuf, rdataSec->base, execSecs, imgBase, imgSize);
    ProbeEngineStringXrefs("WorldRenderer::Draw::Modules", rdataBuf, rdataSec->base, execSecs, imgBase, imgSize);
    ProbeEngineStringXrefs("SettingsManager", rdataBuf, rdataSec->base, execSecs, imgBase, imgSize);
    ProbeEngineStringXrefs("StereoVrEnable", rdataBuf, rdataSec->base, execSecs, imgBase, imgSize);
    ProbeEngineStringXrefs("StereoSplitScreenEnable", rdataBuf, rdataSec->base, execSecs, imgBase, imgSize);
    ProbeEngineStringXrefs("SplitScreenTestViewCount", rdataBuf, rdataSec->base, execSecs, imgBase, imgSize);

    uintptr_t vtblDx11Disp = 0, vtblGameRender = 0, vtblWorldRender = 0, vtblClientSet = 0, vtblUiSet = 0;
    uintptr_t vtblVeniceFpsCam = 0, vtblFpsCam = 0;
    for (const auto& rc : resolved) {
        if (std::strcmp(rc.spec->name, "Dx11DisplaySettings") == 0) vtblDx11Disp = rc.vtableVa;
        else if (std::strcmp(rc.spec->name, "GameRenderSettings") == 0) vtblGameRender = rc.vtableVa;
        else if (std::strcmp(rc.spec->name, "WorldRenderSettings") == 0) vtblWorldRender = rc.vtableVa;
        else if (std::strcmp(rc.spec->name, "ClientSettings") == 0) vtblClientSet = rc.vtableVa;
        else if (std::strcmp(rc.spec->name, "UISettings") == 0) {
            vtblUiSet = rc.vtableVa;
            if (vtblUiSet) g_cachedUISettingsVTable.store(vtblUiSet, std::memory_order_relaxed);
        }
        else if (std::strcmp(rc.spec->name, "VeniceFPSCamera") == 0) vtblVeniceFpsCam = rc.vtableVa;
        else if (std::strcmp(rc.spec->name, "FPSCamera") == 0) vtblFpsCam = rc.vtableVa;
    }

    // 先走已实锤的 10ns 静态单例指针链读取活动相机与 GameRenderer，避免按 F8 时全堆扫描卡顿
    int fastFoundCameras = 0;
    if (scanHeapCameras) {
        uintptr_t grPtr = 0;
        if (SafeRead(imgBase + kRvaGameRendererSingleton, &grPtr, sizeof(grPtr)) && grPtr) {
            uintptr_t rvPtr = 0;
            SafeRead(grPtr + 0x60, &rvPtr, sizeof(rvPtr));
            std::stringstream gs;
            gs << "  [Singleton FastPath] g_gameRenderer=0x" << std::hex << std::uppercase << grPtr
               << " m_views[0]=0x" << rvPtr;
            bf1vr::Log(gs.str());
        }

        uintptr_t mgrHolder = 0, camMgr = 0, mgrVptr = 0;
        if (SafeRead(imgBase + kRvaCamViewMgrPtr, &mgrHolder, sizeof(mgrHolder)) && mgrHolder &&
            SafeRead(mgrHolder, &camMgr, sizeof(camMgr)) && camMgr &&
            SafeRead(camMgr, &mgrVptr, sizeof(mgrVptr)) && mgrVptr == (imgBase + kRvaCamViewMgrVTable))
        {
            uintptr_t activeCam = 0, camVptr = 0;
            if (SafeRead(camMgr + 0x208, &activeCam, sizeof(activeCam)) && activeCam &&
                SafeRead(activeCam, &camVptr, sizeof(camVptr)))
            {
                std::string typeNm;
                const char* lbl = "ActiveCamera";
                if (camVptr == vtblVeniceFpsCam) lbl = "VeniceFPSCamera";
                else if (camVptr == vtblFpsCam)  lbl = "FPSCamera";
                else if (ReadObjectTypeName(activeCam, typeNm)) lbl = typeNm.c_str();
                DumpCameraInstance(lbl, activeCam, 0x1A0);
                ++fastFoundCameras;
            }
        }
    }

    const bool needHeapSettings =
        (g_cachedWorldRenderSettings.load(std::memory_order_relaxed) == 0) ||
        (g_cachedUISettings.load(std::memory_order_relaxed) == 0 && vtblUiSet != 0);
    if (needHeapSettings || (scanHeapCameras && fastFoundCameras == 0)) {
        bool foundDx11 = false, foundGameRender = false, foundWorldRender = false, foundClientSet = false;
        bool foundUiSet = (vtblUiSet == 0);
        int foundCameras = fastFoundCameras;

        MEMORY_BASIC_INFORMATION mbi{};
        uintptr_t cur = 0x1000000;
        constexpr uintptr_t kMaxUserAddr = 0x00007FFFFFF00000ULL;
        std::vector<uint8_t> pageBuf;

        while (cur < kMaxUserAddr && VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == sizeof(mbi)) {
            uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            const bool isReadableRw =
                (mbi.State == MEM_COMMIT) &&
                (mbi.Type == MEM_PRIVATE) &&
                ((mbi.Protect & (PAGE_READWRITE | PAGE_READONLY)) != 0) &&
                ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0);

            if (isReadableRw && mbi.RegionSize <= 64 * 1024 * 1024) {
                uintptr_t regBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
                if (!(regBase >= imgBase && regBase < imgBase + imgSize)) {
                    constexpr size_t kChunk = 256 * 1024;
                    pageBuf.resize((std::min)(mbi.RegionSize, kChunk));
                    for (size_t cOff = 0; cOff < mbi.RegionSize; cOff += kChunk) {
                        size_t len = (std::min)(kChunk, mbi.RegionSize - cOff);
                        if (!SafeRead(regBase + cOff, pageBuf.data(), len)) continue;
                        for (size_t q = 0; q + 16 <= len; q += 8) {
                            uintptr_t vptr = *reinterpret_cast<const uintptr_t*>(pageBuf.data() + q);
                            uintptr_t objVa = regBase + cOff + q;
                            if (!foundDx11 && vtblDx11Disp && vptr == vtblDx11Disp) {
                                foundDx11 = true;
                                LogSettingsInstance("Dx11DisplaySettings", objVa, imgBase, imgSize);
                            } else if (!foundGameRender && vtblGameRender && vptr == vtblGameRender) {
                                foundGameRender = true;
                                LogSettingsInstance("GameRenderSettings", objVa, imgBase, imgSize);
                            } else if (!foundWorldRender && vtblWorldRender && vptr == vtblWorldRender) {
                                foundWorldRender = true;
                                g_cachedWorldRenderSettings.store(objVa, std::memory_order_relaxed);
                                LogSettingsInstance("WorldRenderSettings", objVa, imgBase, imgSize);
                            } else if (!foundClientSet && vtblClientSet && vptr == vtblClientSet) {
                                foundClientSet = true;
                                LogSettingsInstance("ClientSettings", objVa, imgBase, imgSize);
                            } else if (!foundUiSet && vtblUiSet && vptr == vtblUiSet) {
                                // 验证 UISettings::DrawEnable (+0x48) 属于合法布尔字节 (0 或 1)，避免误匹配栈/垃圾副本
                                uint8_t drawByte = 0xFF;
                                if (SafeRead(objVa + 0x48, &drawByte, 1) && (drawByte == 0 || drawByte == 1)) {
                                    foundUiSet = true;
                                    g_cachedUISettings.store(objVa, std::memory_order_relaxed);
                                    LogSettingsInstance("UISettings", objVa, imgBase, imgSize);
                                }
                            } else if (scanHeapCameras && foundCameras < 4 &&
                                       ((vtblVeniceFpsCam && vptr == vtblVeniceFpsCam) ||
                                        (vtblFpsCam && vptr == vtblFpsCam)))
                            {
                                ++foundCameras;
                                const char* lbl = (vptr == vtblVeniceFpsCam) ? "VeniceFPSCamera" : "FPSCamera";
                                DumpCameraInstance(lbl, objVa, 0x1A0);
                            }
                        }

                        if (!scanHeapCameras && foundDx11 && foundGameRender && foundWorldRender && foundClientSet && foundUiSet) {
                            break;
                        }
                    }
                }
            }
            if (!scanHeapCameras && foundDx11 && foundGameRender && foundWorldRender && foundClientSet && foundUiSet) {
                break;
            }
            if (next <= cur) break;
            cur = next;
        }

        if (scanHeapCameras && foundCameras == 0) {
            bf1vr::Log("  [Live Camera Instance] No live VeniceFPSCamera/FPSCamera instance matched on heap right now.");
        }
    }

    if (scanHeapCameras) {
        LogWeaponBridgeDiagnostics();
    }

    bf1vr::Log("[FrostbiteTypeProbe] Read-only snapshot completed cleanly.");
    bf1vr::Log("======================================================================");
}

uintptr_t FrostbiteTypeProbe::GetVerifiedWorldRenderSettings() {
    uintptr_t addr = g_cachedWorldRenderSettings.load(std::memory_order_relaxed);
    if (!addr) return 0;
    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return 0;
    uintptr_t expectedVptr = reinterpret_cast<uintptr_t>(hExe) + kRvaWorldRenderSettingsVTable;
    uintptr_t liveVptr = 0;
    if (FastSafeRead(addr, &liveVptr, sizeof(liveVptr)) && liveVptr == expectedVptr) {
        return addr;
    }
    return 0;
}

uintptr_t FrostbiteTypeProbe::GetVerifiedUISettings() {
    uintptr_t addr = g_cachedUISettings.load(std::memory_order_relaxed);
    uintptr_t expectedVptr = g_cachedUISettingsVTable.load(std::memory_order_relaxed);
    if (!addr || !expectedVptr) return 0;
    uintptr_t liveVptr = 0;
    if (FastSafeRead(addr, &liveVptr, sizeof(liveVptr)) && liveVptr == expectedVptr) {
        return addr;
    }
    return 0;
}

uintptr_t FrostbiteTypeProbe::GetResolvedVTable(const char* className) {
    if (!className) return 0;
    std::lock_guard<std::mutex> lock(g_vtableCacheMutex);
    auto it = g_resolvedVTables.find(className);
    return (it != g_resolvedVTables.end()) ? it->second : 0;
}

uintptr_t FrostbiteTypeProbe::ResolveObjectTypeInfo(uintptr_t objectPtr) {
    if (objectPtr < 0x10000 || objectPtr > 0x00007FFFFFFE0000ULL) return 0;
    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) return 0;

    uintptr_t vptr = 0;
    if (!FastSafeRead(objectPtr, &vptr, sizeof(vptr))) return 0;
    if (layout.hasRdata && (vptr < layout.rdataSec.base || vptr + 8 > layout.rdataSec.base + layout.rdataSec.size)) {
        return 0;
    }

    uintptr_t fn0 = 0;
    if (!FastSafeRead(vptr, &fn0, sizeof(fn0))) return 0;
    if (!IsInExecSections(fn0, layout.execSecs)) return 0;

    return TryResolveGetTypeTarget(fn0, layout.execSecs, true);
}

uintptr_t FrostbiteTypeProbe::ResolveObjectInfoDataRva(uintptr_t objectPtr) {
    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) return 0;

    uintptr_t tiVa = ResolveObjectTypeInfo(objectPtr);
    if (!tiVa) return 0;

    uintptr_t infoDataVa = 0;
    if (!FastSafeRead(tiVa, &infoDataVa, sizeof(infoDataVa))) return 0;
    if (infoDataVa < layout.imgBase || infoDataVa >= layout.imgBase + layout.imgSize) return 0;

    return infoDataVa - layout.imgBase;
}

bool FrostbiteTypeProbe::ReadObjectTypeName(uintptr_t objectPtr, std::string& outName) {
    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) return false;

    uintptr_t infoRva = ResolveObjectInfoDataRva(objectPtr);
    if (!infoRva) return false;

    uintptr_t namePtr = 0;
    if (!FastSafeRead(layout.imgBase + infoRva, &namePtr, sizeof(namePtr))) return false;
    return ReadAsciiStringFast(namePtr, outName, 96);
}

bool FrostbiteTypeProbe::InheritsFromInfoDataRva(uintptr_t objectPtr, uintptr_t ancestorInfoDataRva, int maxDepth) {
    if (!ancestorInfoDataRva) return false;
    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) return false;

    uintptr_t curInfoRva = ResolveObjectInfoDataRva(objectPtr);
    for (int depth = 0; depth < maxDepth && curInfoRva != 0; ++depth) {
        if (curInfoRva == ancestorInfoDataRva) return true;

        // ClassInfoData::super_ti_va 位于 +0x20，指向父类 TypeInfo*，其 +0x00 为父类 ClassInfoData*
        uintptr_t superTiVa = 0;
        if (!FastSafeRead(layout.imgBase + curInfoRva + 0x20, &superTiVa, sizeof(superTiVa)) || !superTiVa) {
            break;
        }
        uintptr_t superInfoVa = 0;
        if (!FastSafeRead(superTiVa, &superInfoVa, sizeof(superInfoVa))) {
            break;
        }
        if (superInfoVa < layout.imgBase || superInfoVa >= layout.imgBase + layout.imgSize) {
            break;
        }
        uintptr_t nextRva = superInfoVa - layout.imgBase;
        if (nextRva == curInfoRva) break; // 防自循环 (如 Camera::super == Camera)
        curInfoRva = nextRva;
    }
    return false;
}

} // namespace bf1vr::bf1
