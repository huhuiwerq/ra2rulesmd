// ============================================================
//  AutoCrate_SyringeCompat.h — 官方 Syringe.h 的最小替身
//
//  用途：没有官方 Syringe.h 时，让 AutoCrateHook.cpp 能直接编译。
//
//  ★ 有官方头时优先用官方头：在 AutoCrateHook.cpp 顶部定义
//      AUTOCRATE_USE_OFFICIAL_SYRINGE_H
//    它就会改 include <Syringe.h>，本文件不参与编译。
//
//  本文件只提供两样东西，和参考实现（BoardingDistance）用的是同一套：
//    1. REGISTERS —— hook 回调收到的寄存器快照，按方法读写；
//    2. EXPORT_FUNC(name) —— 生成 hook 回调的函数头。
//
//  hook 回调的返回值是「接着执行的下一条指令地址」。被 jmp 覆盖掉的那几条
//  指令必须由回调自己补上，否则游戏逻辑就断了。
//
//  注：本文件早期版本还提供过 .syhks00 段的 HookDecl/HostDecl 结构，
//  现在整套段机制已去掉 —— 参考实现证明 Syringe 用 <DLL名>.inj 文本
//  就能拿到 hook 清单，不需要段，也就不需要往段里塞占位条目。
// ============================================================

#pragma once

#if !defined(AUTOCRATE_USE_OFFICIAL_SYRINGE_H)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>

// ------------------------------------------------------------
// 寄存器快照
//
// 官方 Syringe.h 里同名的结构用的是「字段在大写、访问走方法」的写法，
// 所以这里给出一组重载方法：
//     R->ESI()            读
//     R->EAX(0x12345678)  写
// 回调返回之后加载器会把这份快照写回真实寄存器，改动才生效。
// ------------------------------------------------------------
struct REGISTERS {
    std::uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, eip;

    std::uint32_t EAX() const { return eax; }
    void EAX(std::uint32_t v) { eax = v; }
    std::uint32_t ECX() const { return ecx; }
    void ECX(std::uint32_t v) { ecx = v; }
    std::uint32_t EDX() const { return edx; }
    void EDX(std::uint32_t v) { edx = v; }
    std::uint32_t EBX() const { return ebx; }
    void EBX(std::uint32_t v) { ebx = v; }
    std::uint32_t ESP() const { return esp; }
    void ESP(std::uint32_t v) { esp = v; }
    std::uint32_t EBP() const { return ebp; }
    void EBP(std::uint32_t v) { ebp = v; }
    std::uint32_t ESI() const { return esi; }
    void ESI(std::uint32_t v) { esi = v; }
    std::uint32_t EDI() const { return edi; }
    void EDI(std::uint32_t v) { edi = v; }
    std::uint32_t EIP() const { return eip; }
    void EIP(std::uint32_t v) { eip = v; }
};

// ------------------------------------------------------------
// 一个 hook 回调：
//   EXPORT_FUNC(MyHook) { ... return 下一条指令地址; }
// 展开成 extern "C" __declspec(dllexport) DWORD __stdcall MyHook(REGISTERS* R)
//
// __stdcall 在 32 位下会把导出名修饰成 _MyHook@4，而 .inj 里写的是不带
// 修饰的名字，所以 AutoCrateHook.def 里要显式映射一次：
//     AutoCrate_Tick=_AutoCrate_Tick@4
// ------------------------------------------------------------
#if !defined(EXPORT_FUNC)
#  define EXPORT_FUNC(name) \
      extern "C" __declspec(dllexport) DWORD __stdcall name(REGISTERS* R)
#endif

#endif  // AUTOCRATE_USE_OFFICIAL_SYRINGE_H