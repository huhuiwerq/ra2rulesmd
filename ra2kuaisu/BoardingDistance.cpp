// ===========================================================================
//  BoardingDistance.cpp  (v10)
//  ---------------------------------------------------------------------------
//  v9 的崩溃（日志：init v9 同一秒 exit code C0000005，EIP = 0x25E58A88，
//  该地址落在堆上而不是任何模块的代码段）：
//
//    我们的回调在"目标还远"的分支上，先无条件做了三次操作：
//        pTarget->InLimbo            （YRPP 成员访问）
//        pTarget->WhatAmI()          （虚函数 → call [vtable+0x2C]）
//        pTarget->GetTechnoType()    （虚函数）
//    只要 [pSelf+0x500] 里那枚指针是已被释放的对象，读 [ptr] 拿到的是垃圾
//    vtable，虚调用就把 EIP 送到堆地址 —— 正是 0x25E58A88 这个形状。
//
//  v10 的原则：**不装载时和原版完全一致**。
//    1. 不做任何虚调用（删掉 WhatAmI / GetTechnoType / InLimbo /
//       SetDestination），一律用引擎自己在 0x70D8F0 里用的那几个偏移做纯内存判断：
//          [pTarget+0x14] & 1   ← 引擎判“目标是否有效”的同款位
//          [pTarget+0x90]       ← 引擎判“能否进入”的同款位
//    2. 每次解引用前用 VirtualQuery 确认该地址真的可读，读不动就原样放行。
//    3. 距离判定用 +0x9C 的 Location（纯整数，1 格 = 256 lepton），
//       先算距离再谈别的，远就直接交给原版。
//    4. 命中时用 0x00710670（PassengerList::Add，v6 实测跑通过的那条）装载，
//       然后按引擎自己的写法把 +0x5A0 / +0x5A4 / +0x500 清零，跳到 0x4D946C。
//    5. 其余所有情况：照原样调一次 0x70D8F0，并把它的真实返回值写回 AL
//       —— 返回值不再被我们篡改，行为与原版逐位一致。
//
//  这样一来，插件"不起作用"时它就是透明的；如果再崩，那崩因不在本插件。
// ===========================================================================

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <Syringe.h>

// ---------------------------------------------------------------------------
// 地址（本机 gamemd 1.001 反汇编确认，换 exe 全部失效）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kResumeAfterCall = 0x004D942C; // call 0x70D8F0 的下一条
static constexpr uintptr_t kJumpTail        = 0x004D946C; // Mission_Enter 收尾
static constexpr uintptr_t kUpdateEnter     = 0x0070D8F0; // bool __thiscall FootClass::UpdateEnter()
static constexpr uintptr_t kPassengersAdd   = 0x00710670; // void __thiscall TechnoClass::AddPassenger(FootClass*)

// ---------------------------------------------------------------------------
// 偏移（同上，来自 0x70D8F0 / 0x4D9427 附近的实际指令）
// ---------------------------------------------------------------------------
static constexpr int  kEnterTarget   = 0x500; // 要进入的目标对象指针，0x70D8F0 第一句就在读它
static constexpr int  kValidFlags    = 0x14;  // bit0 = 目标仍然有效
static constexpr int  kEnterFlag     = 0x90;  // 非 0 = 可以进入
static constexpr int  kLocation      = 0x9C;  // 3 x int32 lepton
static constexpr int  kDestA         = 0x5A0;
static constexpr int  kDestB         = 0x5A4;
static constexpr int  kLeptonPerCell = 256;

static constexpr size_t kSelfReadable = 0x680; // 覆盖到 ESI+0x674
static constexpr size_t kTargetReadable = 0xB0; // 覆盖到 目标+0x9C+4

// ---------------------------------------------------------------------------
// 配置 / 日志
// ---------------------------------------------------------------------------
struct Config {
    bool Enabled  = true;
    int  MaxCells = 2;
    int  Verbose  = 1;
    char IniPath[MAX_PATH] = {};
};
static Config g_cfg;
static bool   g_inited = false;
static int    g_lines  = 0;

static void RawLog(const char* text) {
    char exe[MAX_PATH] = {};
    char path[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exe, MAX_PATH)) return;
    char* slash = strrchr(exe, '\\');
    if (slash) *(slash + 1) = '\0';
    snprintf(path, MAX_PATH, "%sBoardingDistance.log", exe);

    HANDLE h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st; GetLocalTime(&st);
    char line[512];
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s\r\n",
                     st.wHour, st.wMinute, st.wSecond, text);
    DWORD written = 0;
    if (n > 0) WriteFile(h, line, (DWORD)n, &written, nullptr);
    CloseHandle(h);
}

static void Log(const char* fmt, ...) {
    if (!g_cfg.Verbose) return;
    char buf[420];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    RawLog(buf);
}

static void EnsureInit() {
    if (g_inited) return;
    g_inited = true;

    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* slash = strrchr(exe, '\\');
    if (slash) *(slash + 1) = '\0';
    snprintf(g_cfg.IniPath, MAX_PATH, "%sBoardingDistance.ini", exe);

    const char* sec = "BoardingDistance";
    g_cfg.Enabled  = GetPrivateProfileIntA(sec, "Enabled", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxCells = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose  = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;

    Log("init v10: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 安全读取：不靠猜测指针是否有效，直接问系统
// ---------------------------------------------------------------------------
static bool Readable(const void* p, size_t bytes) {
    if (!p || bytes == 0) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & PAGE_NOACCESS) return false;
    if (mbi.Protect & PAGE_GUARD) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(p);
    const uintptr_t end   = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return start + bytes <= end;
}

static DWORD ResumeWith(REGISTERS* R, bool flag) {
    R->EAX((R->EAX() & 0xFFFFFF00u) | (flag ? 1u : 0u));
    return kResumeAfterCall;
}

// ---------------------------------------------------------------------------
// 主 hook：0x4D9427 的 call 0x70D8F0
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    if (!Readable(reinterpret_cast<void*>(self), kSelfReadable))
        return ResumeWith(R, false);

    if (g_cfg.Enabled && g_cfg.MaxCells > 0) {
        void* pRaw = *reinterpret_cast<void**>(self + kEnterTarget);
        if (pRaw && Readable(pRaw, kTargetReadable)) {
            const uintptr_t tgt = reinterpret_cast<uintptr_t>(pRaw);
            const unsigned char validFlag = *reinterpret_cast<unsigned char*>(tgt + kValidFlags);
            const unsigned char enterFlag = *reinterpret_cast<unsigned char*>(tgt + kEnterFlag);

            // 和第引擎同款的两道门：目标仍有效、且允许进入
            if ((validFlag & 1u) && enterFlag) {
                const int sx = *reinterpret_cast<int*>(self + kLocation);
                const int sy = *reinterpret_cast<int*>(self + kLocation + 4);
                const int tx = *reinterpret_cast<int*>(tgt + kLocation);
                const int ty = *reinterpret_cast<int*>(tgt + kLocation + 4);

                int dxl = sx - tx; if (dxl < 0) dxl = -dxl;
                int dyl = sy - ty; if (dyl < 0) dyl = -dyl;
                const int dx = dxl / kLeptonPerCell;
                const int dy = dyl / kLeptonPerCell;

                if (dx <= g_cfg.MaxCells && dy <= g_cfg.MaxCells) {
                    // 装载：v6 实测跑通的 0x00710670（PassengerList::Add）
                    *reinterpret_cast<void**>(self + kDestA) = nullptr;
                    *reinterpret_cast<void**>(self + kDestB) = nullptr;
                    *reinterpret_cast<void**>(self + kEnterTarget) = nullptr;
                    reinterpret_cast<void(__thiscall*)(void*, void*)>(kPassengersAdd)(pRaw,
                        reinterpret_cast<void*>(self));

                    if (g_lines < 300) {
                        ++g_lines;
                        Log("enter: dx=%d dy=%d (leptons %d/%d) lim=%d -> 装载",
                            dx, dy, dxl, dyl, g_cfg.MaxCells);
                    }
                    return kJumpTail;
                }

                if (g_lines < 300) {
                    ++g_lines;
                    Log("walk: dx=%d dy=%d (leptons %d/%d) lim=%d -> 交给原版",
                        dx, dy, dxl, dyl, g_cfg.MaxCells);
                }
            }
        }
    }

    // 其余情况：原版怎么走就怎么走，返回值不篡改
    const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
        reinterpret_cast<void*>(self));
    return ResumeWith(R, vanilla);
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v10 dll attached");
    }
    return TRUE;
}
