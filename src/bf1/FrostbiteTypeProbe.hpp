#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>
#include <string>

namespace bf1vr::bf1 {

/**
 * 零代码段补丁（Zero-Code-Patch）的寒霜 3 运行时反射、虚表（VTable）与单例只读探测器。
 *
 * 严格遵循逆向铁律：
 *   1. 绝不向 bf1.exe 任何节区写入字节（彻底免疫 Denuvo 0xC0000409 自检）；
 *   2. 绝不使用 DR0..DR7 硬件断点或 VirtualProtect 页面保护（彻底免疫 0x80000004 崩溃）；
 *   3. 基于 docs/frostbite-reflection-db.md 已实锤的 TypeInfoData 锚点，在解密后的进程内存中：
 *      - 定位核心类（UISettings / Camera 子类 / Settings / Soldier / Weapon / Health / IK）的 TypeInfo*、getType() 与 .rdata 虚函数表；
 *      - 通过 .pdata (RtlLookupFunctionEntry) 与字符串交叉引用定位引擎入口及全局指针；
 *      - 在主菜单或战壕内按 F8 时，只读转储实时生效的 Settings、活动相机、本地士兵、武器、血量与弹药诊断快照。
 */
class FrostbiteTypeProbe {
public:
    // 在游戏启动代码段解密完成后（如第 180 帧）自动执行一次静态结构/虚表只读快照，
    // 亦可在战役战壕内按 F8 手动触发活动对象现场只读快照。
    static void RunReadOnlySnapshot(const char* triggerReason, bool scanHeapCameras);

    // 返回经 VTable (+0x2C17EA8) 校验通过的 WorldRenderSettings 实例地址（若无效则返回 0）
    static uintptr_t GetVerifiedWorldRenderSettings();

    // 返回经 UISettings VTable 校验通过的 UISettings 实例地址（+0x0048 DrawEnable，若无效则返回 0）
    static uintptr_t GetVerifiedUISettings();

    // 查询指定寒霜类（如 "UISettings" / "ClientSoldierEntity" / "ClientIKComponent"）已解析的 VTable VA（未解析返回 0）
    static uintptr_t GetResolvedVTable(const char* className);

    // 零函数调用安全解析任意 ITypedObject 的 TypeInfo* VA（穿透 .link/.xcode E9/EB 跳板解码 lea rax,[rip+disp]）
    static uintptr_t ResolveObjectTypeInfo(uintptr_t objectPtr);

    // 零函数调用安全解析任意 ITypedObject 的 TypeInfoData RVA（相对于 bf1.exe 基址，失败返回 0）
    static uintptr_t ResolveObjectInfoDataRva(uintptr_t objectPtr);

    // 读取任意 ITypedObject 的反射类名字符串（只读 SEH 保护，失败返回 false）
    static bool ReadObjectTypeName(uintptr_t objectPtr, std::string& outName);

    // 沿 ClassInfoData::super_ti_va (+0x20) 继承链安全向上追溯，判断对象是否派生自指定祖先 InfoData RVA
    static bool InheritsFromInfoDataRva(uintptr_t objectPtr, uintptr_t ancestorInfoDataRva, int maxDepth = 8);

    // Wave 9: 100% 视觉无损多核并行任务与 DX11 命令分发加速（幂等、SEH 保护、零代码补丁、退出/关闭 100% 还原引擎原值）
    static void ApplyLosslessMulticoreOverrides(bool enable);

    // Wave 9.3.1: 若 frame 180 早期快照时部分 Settings 尚未实例化，按需轻量补扫缺失单例（不重扫 .rdata/.link）
    static bool RefreshMissingSettingsInstances();

    // 返回核心多核 Settings（ShaderSystemSettings / GameRenderSettings）是否已缓存且 VTable 校验有效
    static bool HasCoreMulticoreSettings();

    // Branch 6 纯函数：异构大小核 (Intel 12-15代 / Core Ultra) 优先按 P 核数 clamp(pCoreCount, 4, 8) 计算寒霜工作线程上限，
    // 防止工作线程溢入低频 E 核；同构 CPU 保持 min(physicalCores, 8) 上限（寒霜 3 内部每线程对象池硬上限 8 槽）。
    static constexpr uint32_t ComputeRecommendedWorkerCoreCap(
        uint32_t physicalCores,
        uint32_t pCoreCount,
        bool isHybrid) noexcept
    {
        if (isHybrid && pCoreCount > 0u) {
            return (pCoreCount < 4u) ? 4u : ((pCoreCount > 8u) ? 8u : pCoreCount);
        }
        return (physicalCores > 8u) ? 8u : ((physicalCores == 0u) ? 4u : physicalCores);
    }
};

} // namespace bf1vr::bf1
