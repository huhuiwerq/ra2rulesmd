// ============================================================
//  AutoCrate_SyringeCompat.h — Syringe 扩展 DLL 的最小兼容头
//
//  用途：在没有官方 Syringe.h 时，让 AutoCrateHook.cpp 能直接编译。
//
//  ★ 重要：如果你手上有 Syringe 发行包 / Ares 源码里的官方
//    Syringe.h，请优先用官方头，把 AutoCrateHook.cpp 里的
//    #include "AutoCrate_SyringeCompat.h" 改成 #include "Syringe.h"。
//    本文件只是按公开资料复刻的替身，字段顺序以官方头为准。
//
//  依据（公开资料）：
//   - Syringe 由 pd 开发，把 DLL 代码注入运行中的 gamemd.exe；
//   - 加载器靠 DLL 的 .syhks00 段里的 16 字节 HookDecl 识别 hook host；
//   - HookDecl 含：hook 地址、被覆盖的字节数、指向 hook 名字的指针；
//   - 没有 .syhks00 时可用 <dll名>.inj 文本，每行 "0x00401000 = Name, 5"；
//   - 可选导出 SyringeHandshake（0x100 字节消息缓冲，遵守 cchMessage）；
//   - 可选 .syexe00 段 + declhost 限定可接受的 exe。
// ============================================================

#pragma once

#include <cstdint>

namespace syringe {

// Syringe.h 的寄存器结构：hook proc 收到指向它的指针，
// 改里面的字段就等于改游戏寄存器。
struct Registers {
    std::uint32_t EAX;
    std::uint32_t ECX;
    std::uint32_t EDX;
    std::uint32_t EBX;
    std::uint32_t ESP;
    std::uint32_t EBP;
    std::uint32_t ESI;
    std::uint32_t EDI;
    std::uint32_t EIP;
};

// 一条 hook 声明。加载器按 16 字节一条遍历 .syhks00 段。
// 名字为空（=0）的条目会被跳过——正好用来占位，让加载器
// 把本 DLL 认作 hook host，但一个补丁都不打。
struct HookDecl {
    std::uint32_t address;   // 要 hook 的地址（游戏模块内地址）
    std::uint32_t size;      // 被覆盖的字节数，必须 >= 5（一条 jmp）
    std::uint32_t name;      // 指向 hook 函数名的指针
    std::uint32_t reserved;  // 保留，填 0
};

static_assert(sizeof(HookDecl) == 16, "HookDecl 必须是 16 字节");

// 可选：限定本 DLL 只接受哪些 exe。结构细节以官方 Syringe.h 为准，
// 骨架里默认不启用，仅给出段名与写法位置。
struct HostDecl {
    std::uint32_t checksum;  // exe 校验值；0 = 不校验
    std::uint32_t name;      // 指向 exe 名字符串的指针
};

constexpr const char* kHooksSection = ".syhks00";
constexpr const char* kHostsSection = ".syexe00";

}  // namespace syringe

// 把数据放进指定 PE 段。
//
// 关键：MSVC 里 __declspec(allocate("<段>")) 之前，该段必须已用 #pragma section
// 声明过，否则报
//   error C2341: '<段>': segment must be defined using #pragma data_seg,
//                 code_seg or section prior to use
// 所以把声明做进宏本体（__pragma(section(...))）：声明紧贴 allocate，
// 不依赖 include 顺序，也不会因为某个条件编译分支没走到而漏掉。
#if defined(_MSC_VER)
#  pragma section(".syhks00", read)
#  define SYRINGE_DECLARE_SECTION(name) __pragma(section(name, read))
#  define SYRINGE_SECTION(name) __declspec(allocate(name))
#  define SYRINGE_USED
#else
#  define SYRINGE_DECLARE_SECTION(name)
#  define SYRINGE_SECTION(name) __attribute__((section(name), used))
#  define SYRINGE_USED __attribute__((used))
#endif

// 一条“空” hook 声明：全 0，加载器会跳过它，但段本身存在，
// 于是把本 DLL 认作 Syringe 兼容的 hook host。
#define SYRINGE_EMPTY_HOOK_DECL(varname)                       \
    SYRINGE_DECLARE_SECTION(".syhks00")                        \
    SYRINGE_SECTION(".syhks00") SYRINGE_USED                   \
    static const ::syringe::HookDecl varname = {0u, 0u, 0u, 0u}

// 声明一个真 hook：DEFINE_HOOK(0x00401000, ExampleHook, 5) { ... return 0; }
// 函数体返回 0 表示“原指令照常执行”，返回非 0 表示跳过被覆盖的指令。
//
// 注意 name 字段：官方 Syringe.h 用的是“相对首选映像基址”的指针，
// 由加载器按实际加载基址换算。这里直接用字符串地址是为了让骨架
// 能独立编译；真要打补丁时请改用官方 Syringe.h，别用本宏。
#define DEFINE_HOOK(address, name, size)                                     \
    extern "C" int __cdecl name(::syringe::Registers* regs);                 \
    SYRINGE_DECLARE_SECTION(".syhks00")                                      \
    SYRINGE_SECTION(".syhks00") SYRINGE_USED                                 \
    static const ::syringe::HookDecl syringe_decl_##name = {                 \
        (std::uint32_t)(address), (std::uint32_t)(size),                     \
        (std::uint32_t)(std::uintptr_t)(#name), 0u};                         \
    extern "C" int __cdecl name(::syringe::Registers* regs)

// 同一函数挂第二个地址
#define DEFINE_HOOK_AGAIN(address, name, size)                               \
    SYRINGE_DECLARE_SECTION(".syhks00")                                      \
    SYRINGE_SECTION(".syhks00") SYRINGE_USED                                 \
    static const ::syringe::HookDecl syringe_decl_again_##name = {           \
        (std::uint32_t)(address), (std::uint32_t)(size),                     \
        (std::uint32_t)(std::uintptr_t)(#name), 0u}

// 可选握手：加载器提供 0x100 字节缓冲，DLL 填“结构大小 + 版本串”。
// 字段布局以官方 Syringe.h 为准（公开资料只说明“size + version 串 +
// cchMessage”），骨架默认不导出它——不实现握手也能被加载。
struct SyringeHandshakeInfo {
    std::uint32_t cchMessage;  // 缓冲字节数，由加载器填入（应 >= 0x100）
    char* message;             // 0x100 字节可写缓冲
    std::uint32_t version;     // 返回版本号
};