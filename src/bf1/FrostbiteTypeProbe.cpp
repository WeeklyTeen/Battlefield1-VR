#include "FrostbiteTypeProbe.hpp"
#include "FrostbiteWeaponBridge.hpp"
#include "../module/Logger.hpp"
#include "../module/VRConfig.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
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
// Wave 9.3.1: 所有缓存/全局变量严格只存 RVA（vtableVa - imgBase），杜绝 dxgi.dll 堆/全局变量中出现原始 VTable VA 导致堆扫描自匹配！
std::atomic<uintptr_t> g_cachedUISettingsVTableRva{ 0 };

// Wave 9: 缓存其余 9 个并行任务/分发 Settings 单例及其 VTable RVA（O(1) 校验、零重复全堆扫描）
enum MulticoreSettingsSlot : size_t {
    kSlotThreadSettings = 0,
    kSlotShaderSystemSettings,
    kSlotDx11DisplaySettings,
    kSlotGameRenderSettings,
    kSlotVisualTerrainSettings,
    kSlotVegetationSystemSettings,
    kSlotWaterCommonSettings,
    kSlotEmitterSystemSettings,
    kSlotGameSettings,
    kSlotMulticoreCount
};

struct CachedSettingsPointer {
    std::atomic<uintptr_t> instanceVa{ 0 };
    std::atomic<uintptr_t> vtableRva{ 0 };
};

std::array<CachedSettingsPointer, kSlotMulticoreCount> g_multicoreSettings{};
std::mutex g_multicoreOverrideMutex;
bool g_multicoreOverrideApplied = false;
bool g_multicoreProbeLoggedOnce = false;

struct SavedU32Field {
    uintptr_t objVa = 0;
    uintptr_t vtableRva = 0;
    size_t offset = 0;
    uint32_t origVal = 0;
    bool saved = false;
};

struct SavedI32Field {
    uintptr_t objVa = 0;
    uintptr_t vtableRva = 0;
    size_t offset = 0;
    int32_t origVal = 0;
    bool saved = false;
};

struct SavedBoolField {
    uintptr_t objVa = 0;
    uintptr_t vtableRva = 0;
    size_t offset = 0;
    uint8_t origVal = 0;
    bool saved = false;
};

std::vector<SavedU32Field>  g_savedMulticoreU32;
std::vector<SavedI32Field>  g_savedMulticoreI32;
std::vector<SavedBoolField> g_savedMulticoreBool;

std::mutex g_probeRunMutex;
std::mutex g_vtableCacheMutex;
std::unordered_map<std::string, uintptr_t> g_resolvedVTableRvas;

constexpr uintptr_t kRvaWorldRenderSettingsVTable = 0x2C17EA8;
constexpr uintptr_t kRvaGameRenderSettingsVTable  = 0x2BC34D8;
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
    uintptr_t infoDataRva = 0;
    uintptr_t typeInfoRva = 0;
    uintptr_t getTypeFuncRva = 0;
    uintptr_t vtableRva = 0;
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

bool FastSafeHeapWrite(uintptr_t addr, const void* inBuf, size_t len, uintptr_t imgBase, size_t imgSize) noexcept {
    if (addr < 0x10000 || addr > 0x00007FFFFFFE0000ULL) {
        return false;
    }
    // 严格零代码补丁铁律：绝不向主模块 PE 镜像范围写入任何字节！
    if (imgBase != 0 && imgSize != 0 && addr >= imgBase && addr < imgBase + imgSize) {
        return false;
    }
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), inBuf, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct HostCpuTopologyInfo {
    uint32_t physicalCores = 0;
    uint32_t logicalThreads = 0;
    uint32_t pCoreCount = 0;
    uint32_t eCoreCount = 0;
    uint32_t pCoreLogicalThreads = 0;
    uint8_t  minEfficiencyClass = 0;
    uint8_t  maxEfficiencyClass = 0;
    bool     isHybrid = false;
};

void ParseProcessorCoreTopologyBuffer(
    const uint8_t* buf,
    size_t totalBytes,
    HostCpuTopologyInfo& outTopo) noexcept
{
    outTopo = HostCpuTopologyInfo{};
    if (!buf) {
        return;
    }

    constexpr size_t kHeaderSize = offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor);
    constexpr size_t kEfficiencyClassOffset =
        kHeaderSize + offsetof(PROCESSOR_RELATIONSHIP, EfficiencyClass);
    constexpr size_t kGroupCountOffset =
        kHeaderSize + offsetof(PROCESSOR_RELATIONSHIP, GroupCount);
    constexpr size_t kGroupMaskOffset =
        kHeaderSize + offsetof(PROCESSOR_RELATIONSHIP, GroupMask);

    bool seenCore = false;
    uint8_t minEff = 255;
    uint8_t maxEff = 0;

    // Pass 1: enumerate all physical cores, logical threads, and EfficiencyClass range
    size_t off = 0;
    while (off + kHeaderSize <= totalBytes) {
        LOGICAL_PROCESSOR_RELATIONSHIP rel{};
        DWORD recSize = 0;
        std::memcpy(&rel, buf + off, sizeof(rel));
        std::memcpy(&recSize, buf + off + sizeof(rel), sizeof(recSize));
        if (recSize < kHeaderSize || static_cast<size_t>(recSize) > totalBytes - off) {
            break;
        }
        if (rel == RelationProcessorCore && static_cast<size_t>(recSize) >= kGroupMaskOffset) {
            WORD groupCount = 0;
            std::memcpy(&groupCount, buf + off + kGroupCountOffset, sizeof(groupCount));
            const size_t neededSize =
                kGroupMaskOffset + static_cast<size_t>(groupCount) * sizeof(GROUP_AFFINITY);
            if (static_cast<size_t>(recSize) >= neededSize) {
                ++outTopo.physicalCores;
                BYTE effClass = 0;
                std::memcpy(&effClass, buf + off + kEfficiencyClassOffset, sizeof(effClass));
                if (!seenCore) {
                    minEff = effClass;
                    maxEff = effClass;
                    seenCore = true;
                } else {
                    if (effClass < minEff) minEff = effClass;
                    if (effClass > maxEff) maxEff = effClass;
                }
                for (WORD g = 0; g < groupCount; ++g) {
                    GROUP_AFFINITY ga{};
                    std::memcpy(
                        &ga,
                        buf + off + kGroupMaskOffset + static_cast<size_t>(g) * sizeof(GROUP_AFFINITY),
                        sizeof(ga));
                    KAFFINITY mask = ga.Mask;
                    while (mask != 0) {
                        outTopo.logicalThreads += static_cast<uint32_t>(mask & 1);
                        mask >>= 1;
                    }
                }
            }
        }
        off += static_cast<size_t>(recSize);
    }

    if (!seenCore) {
        return;
    }

    outTopo.minEfficiencyClass = minEff;
    outTopo.maxEfficiencyClass = maxEff;
    outTopo.isHybrid = (maxEff > minEff);

    if (!outTopo.isHybrid) {
        outTopo.pCoreCount = outTopo.physicalCores;
        outTopo.eCoreCount = 0;
        outTopo.pCoreLogicalThreads = outTopo.logicalThreads;
        return;
    }

    // Pass 2: count high-performance P-cores (EfficiencyClass == maxEff) vs E-cores
    off = 0;
    while (off + kHeaderSize <= totalBytes) {
        LOGICAL_PROCESSOR_RELATIONSHIP rel{};
        DWORD recSize = 0;
        std::memcpy(&rel, buf + off, sizeof(rel));
        std::memcpy(&recSize, buf + off + sizeof(rel), sizeof(recSize));
        if (recSize < kHeaderSize || static_cast<size_t>(recSize) > totalBytes - off) {
            break;
        }
        if (rel == RelationProcessorCore && static_cast<size_t>(recSize) >= kGroupMaskOffset) {
            WORD groupCount = 0;
            std::memcpy(&groupCount, buf + off + kGroupCountOffset, sizeof(groupCount));
            const size_t neededSize =
                kGroupMaskOffset + static_cast<size_t>(groupCount) * sizeof(GROUP_AFFINITY);
            if (static_cast<size_t>(recSize) >= neededSize) {
                BYTE effClass = 0;
                std::memcpy(&effClass, buf + off + kEfficiencyClassOffset, sizeof(effClass));
                if (effClass == maxEff) {
                    ++outTopo.pCoreCount;
                    for (WORD g = 0; g < groupCount; ++g) {
                        GROUP_AFFINITY ga{};
                        std::memcpy(
                            &ga,
                            buf + off + kGroupMaskOffset + static_cast<size_t>(g) * sizeof(GROUP_AFFINITY),
                            sizeof(ga));
                        KAFFINITY mask = ga.Mask;
                        while (mask != 0) {
                            outTopo.pCoreLogicalThreads += static_cast<uint32_t>(mask & 1);
                            mask >>= 1;
                        }
                    }
                } else {
                    ++outTopo.eCoreCount;
                }
            }
        }
        off += static_cast<size_t>(recSize);
    }
}

void DetectHostCpuTopology(HostCpuTopologyInfo& outTopo) noexcept {
    outTopo = HostCpuTopologyInfo{};

    DWORD reqLen = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &reqLen);
    if (reqLen > 0 && reqLen < 1024 * 1024) {
        std::vector<uint8_t> buf(reqLen);
        if (GetLogicalProcessorInformationEx(
                RelationProcessorCore,
                reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
                &reqLen))
        {
            ParseProcessorCoreTopologyBuffer(
                buf.data(),
                static_cast<size_t>(reqLen),
                outTopo);
        }
    }

    if (outTopo.logicalThreads == 0) {
        DWORD active = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        outTopo.logicalThreads = (active > 0) ? static_cast<uint32_t>(active) : 8u;
    }
    if (outTopo.physicalCores == 0) {
        outTopo.physicalCores = (std::max)(1u, outTopo.logicalThreads / 2u);
        outTopo.pCoreCount = outTopo.physicalCores;
        outTopo.pCoreLogicalThreads = outTopo.logicalThreads;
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

bool HasValidDataContainerHeader(const uint8_t* raw) noexcept {
    uint16_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
    std::memcpy(&w0, raw + 0x08, sizeof(w0));
    std::memcpy(&w1, raw + 0x0A, sizeof(w1));
    std::memcpy(&w2, raw + 0x0C, sizeof(w2));
    std::memcpy(&w3, raw + 0x0E, sizeof(w3));
    const bool valid0 = (w0 >= 1 && w0 <= 32767);
    const bool valid1 = (w1 >= 1 && w1 <= 32767);
    const bool valid2 = (w0 == 0 && w1 == 0 && w2 >= 1 && w2 <= 32767 && w3 == 0);
    return (valid0 || valid1 || valid2) && !(w0 > 32767 && w1 > 32767);
}

bool ValidateWorldRenderSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x4C0]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    if (raw[0x153] > 1 || raw[0x154] > 1 || raw[0x159] > 1 || raw[0x17A] > 1 ||
        raw[0x44B] > 1 || raw[0x456] > 1 || raw[0x457] > 1)
    {
        return false;
    }
    float reflCullFov = 0.0f;
    std::memcpy(&reflCullFov, raw + 0x268, sizeof(reflCullFov));
    return std::isfinite(reflCullFov) && reflCullFov >= 0.0f && reflCullFov <= 10.0f;
}

bool ValidateGameRenderSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x0F0]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    float resScale = 0.0f;
    std::memcpy(&resScale, raw + 0x14, sizeof(resScale));
    if (!std::isfinite(resScale) || resScale < 0.1f || resScale > 4.0f) return false;
    return raw[0x9C] <= 1 && raw[0x9E] <= 1 && raw[0x9F] <= 1 &&
           raw[0xAB] <= 1 && raw[0xAC] <= 1 && raw[0xB8] <= 1;
}

bool ValidateDx11DisplaySettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x138]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    return raw[0xB6] <= 1 && raw[0xB7] <= 1 && raw[0xB8] <= 1 &&
           raw[0x121] <= 1 && raw[0x12E] <= 1 && raw[0x131] <= 1 && raw[0x134] <= 1;
}

bool ValidateClientSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x140]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    uint32_t vrDevType = 0;
    std::memcpy(&vrDevType, raw + 0x30, sizeof(vrDevType));
    return vrDevType <= 32 && raw[0x129] <= 1 && raw[0x13B] <= 1;
}

bool ValidateUISettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x050]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    return raw[0x48] <= 1 && raw[0x49] <= 1 && raw[0x4A] <= 1;
}

bool ValidateThreadSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x028]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    int32_t proc = 0, maxProc = 0, minFree = 0, prio = 0;
    std::memcpy(&proc, raw + 0x10, sizeof(proc));
    std::memcpy(&maxProc, raw + 0x14, sizeof(maxProc));
    std::memcpy(&minFree, raw + 0x1C, sizeof(minFree));
    std::memcpy(&prio, raw + 0x20, sizeof(prio));
    return proc >= -1 && proc <= 256 &&
           maxProc >= -1 && maxProc <= 256 &&
           minFree >= -1 && minFree <= 256 &&
           prio >= -16 && prio <= 16;
}

bool ValidateShaderSystemSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x188]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    int32_t prepJobs = 0;
    uint32_t maxDisp = 0;
    std::memcpy(&prepJobs, raw + 0xC0, sizeof(prepJobs));
    std::memcpy(&maxDisp, raw + 0xC4, sizeof(maxDisp));
    return prepJobs >= -1 && prepJobs <= 128 &&
           maxDisp <= 128 &&
           raw[0x15F] <= 1 && raw[0x160] <= 1 && raw[0x170] <= 1;
}

bool ValidateVisualTerrainSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x1C8]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    uint32_t buildJobs = 0, occJobs = 0, scatJobs = 0;
    std::memcpy(&buildJobs, raw + 0xC4, sizeof(buildJobs));
    std::memcpy(&occJobs, raw + 0xDC, sizeof(occJobs));
    std::memcpy(&scatJobs, raw + 0x128, sizeof(scatJobs));
    return buildJobs <= 128 && occJobs <= 128 && scatJobs <= 128 &&
           raw[0x194] <= 1 && raw[0x1A2] <= 1 && raw[0x1A7] <= 1 && raw[0x1C0] <= 1;
}

bool ValidateVegetationSystemSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x048]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    uint32_t vegJobs = 0;
    std::memcpy(&vegJobs, raw + 0x30, sizeof(vegJobs));
    return vegJobs <= 128 && raw[0x39] <= 1;
}

bool ValidateWaterCommonSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x060]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    uint32_t occJobs = 0, simJobs = 0;
    std::memcpy(&occJobs, raw + 0x24, sizeof(occJobs));
    std::memcpy(&simJobs, raw + 0x44, sizeof(simJobs));
    return occJobs <= 128 && simJobs <= 128 && raw[0x59] <= 1;
}

bool ValidateEmitterSystemSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x0D0]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    int32_t forceJobs = 0;
    std::memcpy(&forceJobs, raw + 0x14, sizeof(forceJobs));
    return forceJobs >= -1 && forceJobs <= 128 &&
           raw[0x99] <= 1 && raw[0x9C] <= 1 && raw[0xC4] <= 1;
}

bool ValidateGameSettings(uintptr_t objVa) noexcept {
    uint8_t raw[0x0F0]{};
    if (!FastSafeRead(objVa, raw, sizeof(raw))) return false;
    if (!HasValidDataContainerHeader(raw)) return false;
    return raw[0xE9] <= 1;
}

uintptr_t LookupResolvedVTableRva(const char* className) {
    if (!className) return 0;
    std::lock_guard<std::mutex> lock(g_vtableCacheMutex);
    auto it = g_resolvedVTableRvas.find(className);
    return (it != g_resolvedVTableRvas.end()) ? it->second : 0;
}

bool IsCachedSlotLive(MulticoreSettingsSlot slot, uintptr_t imgBase) noexcept {
    const uintptr_t obj = g_multicoreSettings[slot].instanceVa.load(std::memory_order_relaxed);
    const uintptr_t rva = g_multicoreSettings[slot].vtableRva.load(std::memory_order_relaxed);
    if (!obj || !rva) return false;
    uintptr_t liveVt = 0;
    return FastSafeRead(obj, &liveVt, sizeof(liveVt)) && liveVt == (imgBase + rva);
}

// 统一堆扫描器：仅在栈/堆中持有 VTable RVA（零原始 VTable VA），跳过本线程栈与主模块镜像，并执行严格结构体大小 + DataContainer + 字段不变量校验
void ScanHeapForMissingSettings(
    const CachedImageLayout& layout,
    bool scanHeapCameras,
    int fastFoundCameras,
    bool logFoundSettings)
{
    const uintptr_t imgBase = layout.imgBase;
    const size_t imgSize = layout.imgSize;
    if (!imgBase || !layout.hasRdata) return;

    const uintptr_t rvaDx11Disp    = LookupResolvedVTableRva("Dx11DisplaySettings");
    const uintptr_t rvaGameRender  = LookupResolvedVTableRva("GameRenderSettings");
    const uintptr_t rvaWorldRender = LookupResolvedVTableRva("WorldRenderSettings");
    const uintptr_t rvaClientSet   = LookupResolvedVTableRva("ClientSettings");
    const uintptr_t rvaUiSet       = LookupResolvedVTableRva("UISettings");
    const uintptr_t rvaThreadSet   = LookupResolvedVTableRva("ThreadSettings");
    const uintptr_t rvaShaderSys   = LookupResolvedVTableRva("ShaderSystemSettings");
    const uintptr_t rvaVisTerrain  = LookupResolvedVTableRva("VisualTerrainSettings");
    const uintptr_t rvaVegSys      = LookupResolvedVTableRva("VegetationSystemSettings");
    const uintptr_t rvaWaterCommon = LookupResolvedVTableRva("WaterCommonSettings");
    const uintptr_t rvaEmitterSys  = LookupResolvedVTableRva("EmitterSystemSettings");
    const uintptr_t rvaGameSet     = LookupResolvedVTableRva("GameSettings");
    const uintptr_t rvaVeniceFpsCam = LookupResolvedVTableRva("VeniceFPSCamera");
    const uintptr_t rvaFpsCam       = LookupResolvedVTableRva("FPSCamera");

    const uintptr_t effectiveWrsRva = rvaWorldRender ? rvaWorldRender : kRvaWorldRenderSettingsVTable;
    const uintptr_t effectiveGrRva  = rvaGameRender ? rvaGameRender : kRvaGameRenderSettingsVTable;

    bool foundDx11        = (rvaDx11Disp == 0)    || IsCachedSlotLive(kSlotDx11DisplaySettings, imgBase);
    bool foundGameRender  = (effectiveGrRva == 0) || IsCachedSlotLive(kSlotGameRenderSettings, imgBase);
    bool foundWorldRender = (effectiveWrsRva == 0) || (FrostbiteTypeProbe::GetVerifiedWorldRenderSettings() != 0);
    bool foundClientSet   = (rvaClientSet == 0)   || !logFoundSettings;
    bool foundUiSet       = (rvaUiSet == 0)       || (FrostbiteTypeProbe::GetVerifiedUISettings() != 0);
    bool foundThreadSet   = (rvaThreadSet == 0)   || IsCachedSlotLive(kSlotThreadSettings, imgBase);
    bool foundShaderSys   = (rvaShaderSys == 0)   || IsCachedSlotLive(kSlotShaderSystemSettings, imgBase);
    bool foundVisTerrain  = (rvaVisTerrain == 0)  || IsCachedSlotLive(kSlotVisualTerrainSettings, imgBase);
    bool foundVegSys      = (rvaVegSys == 0)      || IsCachedSlotLive(kSlotVegetationSystemSettings, imgBase);
    bool foundWaterCommon = (rvaWaterCommon == 0) || IsCachedSlotLive(kSlotWaterCommonSettings, imgBase);
    bool foundEmitterSys  = (rvaEmitterSys == 0)  || IsCachedSlotLive(kSlotEmitterSystemSettings, imgBase);
    bool foundGameSet     = (rvaGameSet == 0)     || IsCachedSlotLive(kSlotGameSettings, imgBase);

    // 优先通过 GameRenderer 单例直读活跃 GameRenderSettings*（+0x48 live / +0x40 shadow / +0x10 兜底），零堆扫误差
    if (!foundGameRender && effectiveGrRva != 0) {
        uintptr_t grPtr = 0;
        if (FastSafeRead(imgBase + kRvaGameRendererSingleton, &grPtr, sizeof(grPtr)) && grPtr) {
            constexpr size_t kGrSettingsOffsets[3] = { 0x48, 0x40, 0x10 };
            for (size_t off : kGrSettingsOffsets) {
                uintptr_t cand = 0, candVptr = 0;
                if (FastSafeRead(grPtr + off, &cand, sizeof(cand)) && cand &&
                    FastSafeRead(cand, &candVptr, sizeof(candVptr)) &&
                    candVptr >= layout.rdataSec.base &&
                    (candVptr - layout.rdataSec.base) < layout.rdataSec.size &&
                    (candVptr - imgBase) == effectiveGrRva &&
                    ValidateGameRenderSettings(cand))
                {
                    foundGameRender = true;
                    g_multicoreSettings[kSlotGameRenderSettings].vtableRva.store(effectiveGrRva, std::memory_order_relaxed);
                    g_multicoreSettings[kSlotGameRenderSettings].instanceVa.store(cand, std::memory_order_relaxed);
                    if (logFoundSettings) {
                        LogSettingsInstance("GameRenderSettings", cand, imgBase, imgSize);
                    }
                    break;
                }
            }
        }
    }

    auto allSettingsFound = [&]() noexcept -> bool {
        return foundDx11 && foundGameRender && foundWorldRender && foundClientSet && foundUiSet &&
               foundThreadSet && foundShaderSys && foundVisTerrain && foundVegSys &&
               foundWaterCommon && foundEmitterSys && foundGameSet;
    };

    if (allSettingsFound() && (!scanHeapCameras || fastFoundCameras > 0)) {
        return;
    }

    ULONG_PTR stackLow = 0, stackHigh = 0;
    GetCurrentThreadStackLimits(&stackLow, &stackHigh);

    const uintptr_t rdataStart = layout.rdataSec.base;
    const size_t rdataSize = layout.rdataSec.size;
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
            const uintptr_t regBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            const uintptr_t regEnd  = regBase + mbi.RegionSize;
            const bool overlapsExe   = (regBase < imgBase + imgSize) && (regEnd > imgBase);
            const bool overlapsStack = (stackHigh > stackLow) && (regBase < stackHigh) && (regEnd > stackLow);

            if (!overlapsExe && !overlapsStack) {
                constexpr size_t kChunk = 256 * 1024;
                pageBuf.resize((std::min)(mbi.RegionSize, kChunk));
                for (size_t cOff = 0; cOff < mbi.RegionSize; cOff += kChunk) {
                    const size_t len = (std::min)(kChunk, mbi.RegionSize - cOff);
                    if (!SafeRead(regBase + cOff, pageBuf.data(), len)) continue;
                    for (size_t q = 0; q + 16 <= len; q += 8) {
                        const uintptr_t vptr = *reinterpret_cast<const uintptr_t*>(pageBuf.data() + q);
                        if (vptr < rdataStart || (vptr - rdataStart) >= rdataSize) continue;
                        const uintptr_t vptrRva = vptr - imgBase;
                        const uintptr_t objVa = regBase + cOff + q;
                        const size_t remInRegion = mbi.RegionSize - (cOff + q);

                        if (!foundDx11 && rvaDx11Disp && vptrRva == rvaDx11Disp) {
                            if (remInRegion >= 0x138 && ValidateDx11DisplaySettings(objVa)) {
                                foundDx11 = true;
                                g_multicoreSettings[kSlotDx11DisplaySettings].vtableRva.store(rvaDx11Disp, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotDx11DisplaySettings].instanceVa.store(objVa, std::memory_order_relaxed);
                                if (logFoundSettings) LogSettingsInstance("Dx11DisplaySettings", objVa, imgBase, imgSize);
                            }
                        } else if (!foundGameRender && effectiveGrRva && vptrRva == effectiveGrRva) {
                            if (remInRegion >= 0x0F0 && ValidateGameRenderSettings(objVa)) {
                                foundGameRender = true;
                                g_multicoreSettings[kSlotGameRenderSettings].vtableRva.store(effectiveGrRva, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotGameRenderSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                                if (logFoundSettings) LogSettingsInstance("GameRenderSettings", objVa, imgBase, imgSize);
                            }
                        } else if (!foundWorldRender && effectiveWrsRva && vptrRva == effectiveWrsRva) {
                            if (remInRegion >= 0x4C0 && ValidateWorldRenderSettings(objVa)) {
                                foundWorldRender = true;
                                g_cachedWorldRenderSettings.store(objVa, std::memory_order_relaxed);
                                if (logFoundSettings) LogSettingsInstance("WorldRenderSettings", objVa, imgBase, imgSize);
                            }
                        } else if (!foundClientSet && rvaClientSet && vptrRva == rvaClientSet) {
                            if (remInRegion >= 0x140 && ValidateClientSettings(objVa)) {
                                foundClientSet = true;
                                if (logFoundSettings) LogSettingsInstance("ClientSettings", objVa, imgBase, imgSize);
                            }
                        } else if (!foundUiSet && rvaUiSet && vptrRva == rvaUiSet) {
                            if (remInRegion >= 0x050 && ValidateUISettings(objVa)) {
                                foundUiSet = true;
                                g_cachedUISettingsVTableRva.store(rvaUiSet, std::memory_order_relaxed);
                                g_cachedUISettings.store(objVa, std::memory_order_relaxed);
                                if (logFoundSettings) LogSettingsInstance("UISettings", objVa, imgBase, imgSize);
                            }
                        } else if (!foundThreadSet && rvaThreadSet && vptrRva == rvaThreadSet) {
                            if (remInRegion >= 0x028 && ValidateThreadSettings(objVa)) {
                                foundThreadSet = true;
                                g_multicoreSettings[kSlotThreadSettings].vtableRva.store(rvaThreadSet, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotThreadSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                            }
                        } else if (!foundShaderSys && rvaShaderSys && vptrRva == rvaShaderSys) {
                            if (remInRegion >= 0x188 && ValidateShaderSystemSettings(objVa)) {
                                foundShaderSys = true;
                                g_multicoreSettings[kSlotShaderSystemSettings].vtableRva.store(rvaShaderSys, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotShaderSystemSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                            }
                        } else if (!foundVisTerrain && rvaVisTerrain && vptrRva == rvaVisTerrain) {
                            if (remInRegion >= 0x1C8 && ValidateVisualTerrainSettings(objVa)) {
                                foundVisTerrain = true;
                                g_multicoreSettings[kSlotVisualTerrainSettings].vtableRva.store(rvaVisTerrain, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotVisualTerrainSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                            }
                        } else if (!foundVegSys && rvaVegSys && vptrRva == rvaVegSys) {
                            if (remInRegion >= 0x048 && ValidateVegetationSystemSettings(objVa)) {
                                foundVegSys = true;
                                g_multicoreSettings[kSlotVegetationSystemSettings].vtableRva.store(rvaVegSys, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotVegetationSystemSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                            }
                        } else if (!foundWaterCommon && rvaWaterCommon && vptrRva == rvaWaterCommon) {
                            if (remInRegion >= 0x060 && ValidateWaterCommonSettings(objVa)) {
                                foundWaterCommon = true;
                                g_multicoreSettings[kSlotWaterCommonSettings].vtableRva.store(rvaWaterCommon, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotWaterCommonSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                            }
                        } else if (!foundEmitterSys && rvaEmitterSys && vptrRva == rvaEmitterSys) {
                            if (remInRegion >= 0x0D0 && ValidateEmitterSystemSettings(objVa)) {
                                foundEmitterSys = true;
                                g_multicoreSettings[kSlotEmitterSystemSettings].vtableRva.store(rvaEmitterSys, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotEmitterSystemSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                            }
                        } else if (!foundGameSet && rvaGameSet && vptrRva == rvaGameSet) {
                            if (remInRegion >= 0x0F0 && ValidateGameSettings(objVa)) {
                                foundGameSet = true;
                                g_multicoreSettings[kSlotGameSettings].vtableRva.store(rvaGameSet, std::memory_order_relaxed);
                                g_multicoreSettings[kSlotGameSettings].instanceVa.store(objVa, std::memory_order_relaxed);
                            }
                        } else if (scanHeapCameras && foundCameras < 4 &&
                                   remInRegion >= 0x1A0 &&
                                   ((rvaVeniceFpsCam && vptrRva == rvaVeniceFpsCam) ||
                                    (rvaFpsCam && vptrRva == rvaFpsCam)))
                        {
                            ++foundCameras;
                            const char* lbl = (vptrRva == rvaVeniceFpsCam) ? "VeniceFPSCamera" : "FPSCamera";
                            DumpCameraInstance(lbl, objVa, 0x1A0);
                        }
                    }

                    if (!scanHeapCameras && allSettingsFound()) {
                        break;
                    }
                }
            }
        }
        if (!scanHeapCameras && allSettingsFound()) {
            break;
        }
        if (next <= cur) break;
        cur = next;
    }

    if (scanHeapCameras && foundCameras == 0) {
        bf1vr::Log("  [Live Camera Instance] No live VeniceFPSCamera/FPSCamera instance matched on heap right now.");
    }
}

} // namespace

void FrostbiteTypeProbe::RunReadOnlySnapshot(const char* triggerReason, bool scanHeapCameras) {
    std::lock_guard<std::mutex> runLock(g_probeRunMutex);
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
        // Wave 9: 寒霜多核并行任务与 DX11 命令分发 Settings 单例 (Build 3779779 实锤 InfoData RVA)
        { "ThreadSettings",                                    0x3DC7728, 0x0028, false },
        { "ShaderSystemSettings",                              0x3E6DD08, 0x0188, false },
        { "VisualTerrainSettings",                             0x3E71C30, 0x01C8, false },
        { "VegetationSystemSettings",                          0x3E76580, 0x0048, false },
        { "WaterCommonSettings",                               0x3F35C00, 0x0060, false },
        { "EmitterSystemSettings",                             0x3E0A798, 0x00D0, false },
        { "GameSettings",                                      0x3E42180, 0x00F0, false },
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
    std::unordered_map<uintptr_t, size_t> tiRvaToIdx;

    for (size_t idx = 0; idx < sizeof(kTargets) / sizeof(kTargets[0]); ++idx) {
        const auto& spec = kTargets[idx];
        ResolvedClassInfo rc{};
        rc.spec = &spec;

        uintptr_t infoDataVa = 0;
        uintptr_t candidateVa = imgBase + spec.expectedInfoRva;
        uintptr_t namePtr = 0;
        std::string nm;
        if (SafeRead(candidateVa, &namePtr, sizeof(namePtr)) && ReadAsciiString(namePtr, nm) && nm == spec.name) {
            infoDataVa = candidateVa;
            rc.infoDataRva = spec.expectedInfoRva;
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
                        infoDataVa = typeinfoSec->base + off;
                        rc.infoDataRva = infoDataVa - imgBase;
                        break;
                    }
                }
            }
        }

        if (infoDataVa) {
            auto findPtrIn = [&](const std::vector<uint8_t>& buf, uintptr_t base) -> uintptr_t {
                for (size_t off = 0; off + 8 <= buf.size(); off += 8) {
                    if (*reinterpret_cast<const uintptr_t*>(buf.data() + off) == infoDataVa) {
                        return base + off;
                    }
                }
                return 0;
            };
            uintptr_t typeInfoVa = findPtrIn(tiBuf, typeinfoSec->base);
            if (!typeInfoVa) {
                typeInfoVa = findPtrIn(dataBuf, dataSec->base);
            }
            if (typeInfoVa >= imgBase && typeInfoVa < imgBase + imgSize) {
                rc.typeInfoRva = typeInfoVa - imgBase;
                tiRvaToIdx[rc.typeInfoRva] = idx;
            }
        }

        resolved.push_back(rc);
    }

    // 单遍扫描 .rdata (11.46 MB)，穿透 .link -> .xcode E9 跳板直接匹配所有主虚函数表（严格仅保存 RVA！）
    for (size_t off = 0; off + 16 <= rdataBuf.size(); off += 8) {
        uintptr_t fn0 = *reinterpret_cast<const uintptr_t*>(rdataBuf.data() + off);
        if (!IsInExecSections(fn0, execSecs)) continue;
        uintptr_t fn1 = *reinterpret_cast<const uintptr_t*>(rdataBuf.data() + off + 8);
        if (!IsInExecSections(fn1, execSecs)) continue;

        uintptr_t targetTi = TryResolveGetTypeTarget(fn0, execSecs, false);
        if (targetTi < imgBase || targetTi >= imgBase + imgSize) continue;

        auto it = tiRvaToIdx.find(targetTi - imgBase);
        if (it != tiRvaToIdx.end()) {
            auto& rc = resolved[it->second];
            if (rc.vtableRva == 0) {
                rc.getTypeFuncRva = fn0 - imgBase;
                rc.vtableRva = (rdataSec->base + off) - imgBase;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_vtableCacheMutex);
        for (const auto& rc : resolved) {
            if (rc.vtableRva) {
                g_resolvedVTableRvas[rc.spec->name] = rc.vtableRva;
            }
        }
    }

    for (const auto& rc : resolved) {
        std::stringstream ss;
        ss << "  [Class] " << std::left << std::setw(50) << rc.spec->name
           << " InfoData=+0x" << std::hex << std::uppercase << rc.infoDataRva
           << " TypeInfo=" << (rc.typeInfoRva ? "+0x" : "0x") << rc.typeInfoRva
           << " getType=" << (rc.getTypeFuncRva ? "+0x" : "0x") << rc.getTypeFuncRva
           << " VTable=" << (rc.vtableRva ? "+0x" : "0x") << rc.vtableRva;
        bf1vr::Log(ss.str());

        if (rc.vtableRva && rc.spec->dumpVtableMethods) {
            std::stringstream vs;
            vs << "    -> VTable[0..15] RVAs:";
            size_t rOff = (imgBase + rc.vtableRva) - rdataSec->base;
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

    uintptr_t rvaVeniceFpsCam = 0, rvaFpsCam = 0;
    for (const auto& rc : resolved) {
        if (!rc.vtableRva) continue;
        if (std::strcmp(rc.spec->name, "Dx11DisplaySettings") == 0) {
            g_multicoreSettings[kSlotDx11DisplaySettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "GameRenderSettings") == 0) {
            g_multicoreSettings[kSlotGameRenderSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "UISettings") == 0) {
            g_cachedUISettingsVTableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "ThreadSettings") == 0) {
            g_multicoreSettings[kSlotThreadSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "ShaderSystemSettings") == 0) {
            g_multicoreSettings[kSlotShaderSystemSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "VisualTerrainSettings") == 0) {
            g_multicoreSettings[kSlotVisualTerrainSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "VegetationSystemSettings") == 0) {
            g_multicoreSettings[kSlotVegetationSystemSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "WaterCommonSettings") == 0) {
            g_multicoreSettings[kSlotWaterCommonSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "EmitterSystemSettings") == 0) {
            g_multicoreSettings[kSlotEmitterSystemSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "GameSettings") == 0) {
            g_multicoreSettings[kSlotGameSettings].vtableRva.store(rc.vtableRva, std::memory_order_relaxed);
        } else if (std::strcmp(rc.spec->name, "VeniceFPSCamera") == 0) {
            rvaVeniceFpsCam = rc.vtableRva;
        } else if (std::strcmp(rc.spec->name, "FPSCamera") == 0) {
            rvaFpsCam = rc.vtableRva;
        }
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
                if (rvaVeniceFpsCam && camVptr == (imgBase + rvaVeniceFpsCam)) lbl = "VeniceFPSCamera";
                else if (rvaFpsCam && camVptr == (imgBase + rvaFpsCam))        lbl = "FPSCamera";
                else if (ReadObjectTypeName(activeCam, typeNm))                lbl = typeNm.c_str();
                DumpCameraInstance(lbl, activeCam, 0x1A0);
                ++fastFoundCameras;
            }
        }
    }

    CachedImageLayout layoutCopy{};
    if (EnsureImageLayoutCached(layoutCopy)) {
        ScanHeapForMissingSettings(layoutCopy, scanHeapCameras, fastFoundCameras, true);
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
    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) {
        HMODULE hExe = GetModuleHandleW(nullptr);
        if (!hExe) return 0;
        layout.imgBase = reinterpret_cast<uintptr_t>(hExe);
    }
    const uintptr_t expectedVptr = layout.imgBase + kRvaWorldRenderSettingsVTable;
    uintptr_t liveVptr = 0;
    if (FastSafeRead(addr, &liveVptr, sizeof(liveVptr)) &&
        liveVptr == expectedVptr &&
        ValidateWorldRenderSettings(addr))
    {
        return addr;
    }
    return 0;
}

uintptr_t FrostbiteTypeProbe::GetVerifiedUISettings() {
    uintptr_t addr = g_cachedUISettings.load(std::memory_order_relaxed);
    uintptr_t rva  = g_cachedUISettingsVTableRva.load(std::memory_order_relaxed);
    if (!addr || !rva) return 0;
    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) {
        HMODULE hExe = GetModuleHandleW(nullptr);
        if (!hExe) return 0;
        layout.imgBase = reinterpret_cast<uintptr_t>(hExe);
    }
    uintptr_t liveVptr = 0;
    if (FastSafeRead(addr, &liveVptr, sizeof(liveVptr)) &&
        liveVptr == (layout.imgBase + rva) &&
        ValidateUISettings(addr))
    {
        return addr;
    }
    return 0;
}

uintptr_t FrostbiteTypeProbe::GetResolvedVTable(const char* className) {
    if (!className) return 0;
    const uintptr_t rva = LookupResolvedVTableRva(className);
    if (!rva) return 0;
    CachedImageLayout layout{};
    if (EnsureImageLayoutCached(layout)) {
        return layout.imgBase + rva;
    }
    HMODULE hExe = GetModuleHandleW(nullptr);
    return hExe ? (reinterpret_cast<uintptr_t>(hExe) + rva) : 0;
}

bool FrostbiteTypeProbe::HasCoreMulticoreSettings() {
    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) return false;
    return IsCachedSlotLive(kSlotShaderSystemSettings, layout.imgBase) &&
           IsCachedSlotLive(kSlotGameRenderSettings, layout.imgBase);
}

bool FrostbiteTypeProbe::RefreshMissingSettingsInstances() {
    std::unique_lock<std::mutex> runLock(g_probeRunMutex, std::try_to_lock);
    if (!runLock.owns_lock()) {
        return false;
    }

    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout) || !layout.hasRdata) {
        runLock.unlock();
        RunReadOnlySnapshot("lazy_3d_ready", false);
        return GetVerifiedWorldRenderSettings() != 0;
    }

    bool hasVtableMap = false;
    {
        std::lock_guard<std::mutex> lock(g_vtableCacheMutex);
        hasVtableMap = !g_resolvedVTableRvas.empty();
    }
    if (!hasVtableMap) {
        runLock.unlock();
        RunReadOnlySnapshot("lazy_3d_ready", false);
        return GetVerifiedWorldRenderSettings() != 0;
    }

    ScanHeapForMissingSettings(layout, false, 0, true);
    const uintptr_t wrs = GetVerifiedWorldRenderSettings();
    const bool hasShader = IsCachedSlotLive(kSlotShaderSystemSettings, layout.imgBase);
    const bool hasGr     = IsCachedSlotLive(kSlotGameRenderSettings, layout.imgBase);
    std::ostringstream oss;
    oss << "[FrostbiteTypeProbe] Lazy 3D settings refresh completed (wrs=0x"
        << std::hex << std::uppercase << wrs << std::dec
        << ", shader=" << (hasShader ? 1 : 0)
        << ", gr=" << (hasGr ? 1 : 0) << ").";
    bf1vr::Log(oss.str());
    return wrs != 0;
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

void FrostbiteTypeProbe::ApplyLosslessMulticoreOverrides(bool enable) {
    std::lock_guard<std::mutex> lock(g_multicoreOverrideMutex);
    if (enable == g_multicoreOverrideApplied) {
        return;
    }

    CachedImageLayout layout{};
    if (!EnsureImageLayoutCached(layout)) {
        return;
    }

    auto verifySlot = [&](MulticoreSettingsSlot slot, uintptr_t& outObj, uintptr_t& outVtRva) noexcept -> bool {
        outObj = g_multicoreSettings[slot].instanceVa.load(std::memory_order_relaxed);
        outVtRva = g_multicoreSettings[slot].vtableRva.load(std::memory_order_relaxed);
        if (!outObj || !outVtRva) return false;
        uintptr_t liveVt = 0;
        return FastSafeRead(outObj, &liveVt, sizeof(liveVt)) && liveVt == (layout.imgBase + outVtRva);
    };

    if (!enable) {
        // 100% 还原全部被提升的引擎原值（含 VTable RVA 重验证与零代码补丁地址校验）
        for (const auto& rec : g_savedMulticoreU32) {
            uintptr_t liveVt = 0;
            if (rec.saved && FastSafeRead(rec.objVa, &liveVt, sizeof(liveVt)) && liveVt == (layout.imgBase + rec.vtableRva)) {
                FastSafeHeapWrite(rec.objVa + rec.offset, &rec.origVal, sizeof(rec.origVal), layout.imgBase, layout.imgSize);
            }
        }
        for (const auto& rec : g_savedMulticoreI32) {
            uintptr_t liveVt = 0;
            if (rec.saved && FastSafeRead(rec.objVa, &liveVt, sizeof(liveVt)) && liveVt == (layout.imgBase + rec.vtableRva)) {
                FastSafeHeapWrite(rec.objVa + rec.offset, &rec.origVal, sizeof(rec.origVal), layout.imgBase, layout.imgSize);
            }
        }
        for (const auto& rec : g_savedMulticoreBool) {
            uintptr_t liveVt = 0;
            if (rec.saved && FastSafeRead(rec.objVa, &liveVt, sizeof(liveVt)) && liveVt == (layout.imgBase + rec.vtableRva)) {
                FastSafeHeapWrite(rec.objVa + rec.offset, &rec.origVal, sizeof(rec.origVal), layout.imgBase, layout.imgSize);
            }
        }
        g_savedMulticoreU32.clear();
        g_savedMulticoreI32.clear();
        g_savedMulticoreBool.clear();
        g_multicoreOverrideApplied = false;
        return;
    }

    // 至少确认主要渲染/着色器 Settings 单例已被 Startup/Lazy Snapshot 缓存；若尚未就绪则等待下一帧再试
    uintptr_t shaderObj = 0, shaderVtRva = 0;
    uintptr_t grObj = 0, grVtRva = 0;
    const bool hasShader = verifySlot(kSlotShaderSystemSettings, shaderObj, shaderVtRva);
    const bool hasGr = verifySlot(kSlotGameRenderSettings, grObj, grVtRva);
    if (!hasShader && !hasGr) {
        return;
    }

    HostCpuTopologyInfo cpuTopo{};
    DetectHostCpuTopology(cpuTopo);
    const bf1vr::FrostbiteThreadBudget budget =
        bf1vr::ComputeFrostbiteThreadBudget(cpuTopo.logicalThreads, cpuTopo.physicalCores);
    // 实机崩溃转储实锤 (BF1OFFLINE.exe+0x8CE47E6): 寒霜 3 BF1 内部每工作线程对象池固定上限 8 槽，
    // 超过 8 的 worker/dispatcher 索引会越界访问导致 0xC0000005！
    // 异构大小核 CPU (Intel 12-15代 / Core Ultra) 优先按高能 P 核数 std::clamp(pCoreCount, 4u, 8u) 封顶，
    // 杜绝工作线程溢入低频 E 核导致帧同步微卡顿。
    const uint32_t workerCoreCap =
        ComputeRecommendedWorkerCoreCap(cpuTopo.physicalCores, cpuTopo.pCoreCount, cpuTopo.isHybrid);
    const uint32_t safePoolJobs = (std::min)(budget.cullJobCount, workerCoreCap);
    const uint32_t safeDispatchJobs = (std::min)(budget.parallelDispatchers, workerCoreCap);

    g_savedMulticoreU32.clear();
    g_savedMulticoreI32.clear();
    g_savedMulticoreBool.clear();

    std::ostringstream diag;
    diag << "[MulticoreProbe] HostCPU=" << cpuTopo.physicalCores << "C/" << cpuTopo.logicalThreads << "T";
    if (cpuTopo.isHybrid) {
        diag << " (Hybrid " << cpuTopo.pCoreCount << "P+" << cpuTopo.eCoreCount << "E"
             << ", effClass=" << static_cast<uint32_t>(cpuTopo.minEfficiencyClass)
             << ".." << static_cast<uint32_t>(cpuTopo.maxEfficiencyClass)
             << ", pCoreCap=" << workerCoreCap << ")";
    }
    diag << " safeCap(dispatch=" << safeDispatchJobs << ",cull=" << safePoolJobs << ")";

    auto boostU32 = [&](uintptr_t obj, uintptr_t vtRva, size_t off, uint32_t target, const char* label) {
        uint32_t orig = 0;
        if (!FastSafeRead(obj + off, &orig, sizeof(orig))) return;
        const uint32_t nextVal = (std::max)(orig, target);
        if (nextVal != orig && FastSafeHeapWrite(obj + off, &nextVal, sizeof(nextVal), layout.imgBase, layout.imgSize)) {
            g_savedMulticoreU32.push_back(SavedU32Field{ obj, vtRva, off, orig, true });
            diag << " | " << label << ":" << orig << "->" << nextVal;
        } else {
            diag << " | " << label << ":" << orig << "(keep)";
        }
    };

    auto boostI32 = [&](uintptr_t obj, uintptr_t vtRva, size_t off, int32_t target, const char* label) {
        int32_t orig = 0;
        if (!FastSafeRead(obj + off, &orig, sizeof(orig))) return;
        if (orig < 0) {
            diag << " | " << label << ":" << orig << "(auto)";
            return;
        }
        const int32_t nextVal = (orig < target) ? target : orig;
        if (nextVal != orig && FastSafeHeapWrite(obj + off, &nextVal, sizeof(nextVal), layout.imgBase, layout.imgSize)) {
            g_savedMulticoreI32.push_back(SavedI32Field{ obj, vtRva, off, orig, true });
            diag << " | " << label << ":" << orig << "->" << nextVal;
        } else {
            diag << " | " << label << ":" << orig << "(keep)";
        }
    };

    auto enableBool = [&](uintptr_t obj, uintptr_t vtRva, size_t off, const char* label) {
        uint8_t orig = 0;
        if (!FastSafeRead(obj + off, &orig, 1) || (orig != 0 && orig != 1)) return;
        const uint8_t one = 1;
        if (orig == 0 && FastSafeHeapWrite(obj + off, &one, 1, layout.imgBase, layout.imgSize)) {
            g_savedMulticoreBool.push_back(SavedBoolField{ obj, vtRva, off, orig, true });
            diag << " | " << label << ":0->1";
        } else {
            diag << " | " << label << ":" << static_cast<int>(orig);
        }
    };

    // 0. 只读诊断 ThreadSettings（启动期由 user.cfg 决定 JobManager 线程池上限）
    uintptr_t thrObj = 0, thrVtRva = 0;
    if (verifySlot(kSlotThreadSettings, thrObj, thrVtRva)) {
        int32_t pCnt = 0, maxP = 0, minFree = 0, prio = 0;
        FastSafeRead(thrObj + 0x10, &pCnt, sizeof(pCnt));
        FastSafeRead(thrObj + 0x14, &maxP, sizeof(maxP));
        FastSafeRead(thrObj + 0x1C, &minFree, sizeof(minFree));
        FastSafeRead(thrObj + 0x20, &prio, sizeof(prio));
        diag << " | ThreadSet(proc=" << pCnt << ",max=" << maxP << ",minFree=" << minFree << ",prio=" << prio << ")";
    }

    // 1. ShaderSystemSettings (严格钳位 <=8；保留 -1 动态批处理与非阻塞流水线，绝不强制开启 DispatchPrepareBlockEnable)
    if (hasShader) {
        boostI32(shaderObj, shaderVtRva, 0x00C0, static_cast<int32_t>(safeDispatchJobs), "Shader.PrepJobs");
        boostU32(shaderObj, shaderVtRva, 0x00C4, safeDispatchJobs, "Shader.MaxDisp");
        enableBool(shaderObj, shaderVtRva, 0x015F, "Shader.SetupJob");
        uint8_t prepBlk = 0;
        if (FastSafeRead(shaderObj + 0x0160, &prepBlk, 1)) {
            diag << " | Shader.PrepBlk=" << static_cast<int>(prepBlk) << "(ro)";
        }
        enableBool(shaderObj, shaderVtRva, 0x0170, "Shader.WorkSteal");
    }

    // 2. Dx11DisplaySettings (严格只读诊断，不强制开启实验性 EndFrameJobEnable / ReleaseCmdJobsEnable)
    uintptr_t dxObj = 0, dxVtRva = 0;
    if (verifySlot(kSlotDx11DisplaySettings, dxObj, dxVtRva)) {
        uint8_t drvThr = 0, endJob = 0, relJob = 0;
        FastSafeRead(dxObj + 0x0121, &drvThr, 1);
        FastSafeRead(dxObj + 0x012E, &endJob, 1);
        FastSafeRead(dxObj + 0x0134, &relJob, 1);
        diag << " | Dx11(drvThr=" << static_cast<int>(drvThr)
             << ",endJob=" << static_cast<int>(endJob)
             << ",relJob=" << static_cast<int>(relJob) << ")";
    }

    // 3. GameRenderSettings (静态模型并行剔除作业 <=8)
    if (hasGr) {
        boostU32(grObj, grVtRva, 0x0050, safePoolJobs, "GR.StaticCullJobs");
        enableBool(grObj, grVtRva, 0x009E, "GR.JobEn");
    }

    // 4. VisualTerrainSettings (地形构建/遮挡/植被散射并行剔除 <=8)
    uintptr_t terObj = 0, terVtRva = 0;
    if (verifySlot(kSlotVisualTerrainSettings, terObj, terVtRva)) {
        boostU32(terObj, terVtRva, 0x00C4, safePoolJobs, "Ter.BuildJobs");
        boostU32(terObj, terVtRva, 0x00DC, safePoolJobs, "Ter.OccJobs");
        boostU32(terObj, terVtRva, 0x0128, safePoolJobs, "Ter.ScatCullJobs");
        enableBool(terObj, terVtRva, 0x0194, "Ter.UpdJobs");
        enableBool(terObj, terVtRva, 0x01A2, "Ter.OccJobEn");
        enableBool(terObj, terVtRva, 0x01A7, "Ter.ScatJobs");
        enableBool(terObj, terVtRva, 0x01C0, "Ter.ParDraw");
    }

    // 5. VegetationSystemSettings (<=8)
    uintptr_t vegObj = 0, vegVtRva = 0;
    if (verifySlot(kSlotVegetationSystemSettings, vegObj, vegVtRva)) {
        boostU32(vegObj, vegVtRva, 0x0030, safePoolJobs, "Veg.Jobs");
        enableBool(vegObj, vegVtRva, 0x0039, "Veg.JobEn");
    }

    // 6. WaterCommonSettings (<=8)
    uintptr_t watObj = 0, watVtRva = 0;
    if (verifySlot(kSlotWaterCommonSettings, watObj, watVtRva)) {
        boostU32(watObj, watVtRva, 0x0024, safePoolJobs, "Water.OccJobs");
        boostU32(watObj, watVtRva, 0x0044, safePoolJobs, "Water.SimJobs");
        enableBool(watObj, watVtRva, 0x0059, "Water.JobEn");
    }

    // 7. EmitterSystemSettings (粒子并行作业 <=8)
    uintptr_t emObj = 0, emVtRva = 0;
    if (verifySlot(kSlotEmitterSystemSettings, emObj, emVtRva)) {
        boostI32(emObj, emVtRva, 0x0014, static_cast<int32_t>(safePoolJobs), "Emit.ForceJobs");
        enableBool(emObj, emVtRva, 0x0099, "Emit.UpdJob");
        enableBool(emObj, emVtRva, 0x009C, "Emit.JobEn");
        enableBool(emObj, emVtRva, 0x00C4, "Emit.QuadSyncJob");
    }

    // 8. GameSettings (核心并行分发开关)
    uintptr_t gsObj = 0, gsVtRva = 0;
    if (verifySlot(kSlotGameSettings, gsObj, gsVtRva)) {
        enableBool(gsObj, gsVtRva, 0x00E9, "Game.CoreParDisp");
    }

    g_multicoreOverrideApplied = true;
    if (!g_multicoreProbeLoggedOnce) {
        g_multicoreProbeLoggedOnce = true;
        bf1vr::Log(diag.str());
    }
}

} // namespace bf1vr::bf1
