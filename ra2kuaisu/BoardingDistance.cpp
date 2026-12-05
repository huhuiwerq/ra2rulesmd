// ===========================================================================
//  BoardingDistance.cpp  (v21)
//  —— 落点沿用 v20（0x4D9427），在此基础上把你给的 v21 里那层 vtable 防御做实
//  ---------------------------------------------------------------------------
//  【设计目标】
//  让步兵在 MaxCells 范围内（默认 2 格）直接进入载具，
//  普通载具（IFV）与战斗要塞都走同一条路。
//
//  【Hook 点】
//  0x4D9427: FootClass::Mission_Enter 里的 call 0x70D8F0
//  （v6 实测有效，ESI 在此处稳定为步兵对象；v13–v19 挂的 0x73A68F 已证伪，
//    那里 ESI 被 `mov esi,[esi+0x30] → call 0x40DD70` 换成了别的对象）
//
//  【核心逻辑】
//  1. 读 [self+0x500] 作为目标载具指针 pRaw。
//  2. 用两方 Location(+0x9C) 算格距（lepton / 256）。
//  3. 格距 <= MaxCells 就调 0x710670（PassengerList::Add）装载，跳 0x4D946C。
//  4. 否则回退原版 0x70D8F0，让步兵照常走过去。
//
//  【本版对 vtable 防御的加强（与上一稿的差别）】
//  上一稿写的是：
//      Readable(pRaw, 4) → vt = *pRaw → Readable(vt, 4) → vtableOk = true
//  但 185 行的 `Readable(pRaw, 0xB0)` 已经把前 4 字节覆盖了，第 190 行恒真；
//  而 `vt` 是垃圾地址时，VirtualQuery 多半也返回“可读”（堆一般都可读）。
//  所以那层判断实际上永远是 true，等于没防。
//
//  这里改成看**这张 vtable 是否落在 PE 映像**（mbi.Type == MEM_IMAGE）：
//  真正的游戏对象，其 vtable 必然在 gamemd/Ares 的映像段里；而堆上的残留
//  指针即使可读也是 MEM_PRIVATE。这才是能拦住悬空对象的判据。
//  日志同时打出 vt，万一还是误判可以直接看数值。
//
//  【配置项】Enabled / DryRun / ClearAfter / MaxCells / Verbose / LogPerSec / MaxLogLines
//  .inj： 4D9427=BoardingDistance_OnMissionEnter,5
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
// 落点常量
// ---------------------------------------------------------------------------
static constexpr uintptr_t kResumeAfterCall = 0x004D942C; // call 0x70D8F0 的下一条
static constexpr uintptr_t kJumpTail        = 0x004D946C; // Mission_Enter 收尾
static constexpr uintptr_t kUpdateEnter     = 0x0070D8F0; // bool __thiscall FootClass::UpdateEnter()
static constexpr uintptr_t kPassengersAdd   = 0x00710670; // void __thiscall TechnoClass::AddPassenger(FootClass*)

static constexpr int kEnterTarget   = 0x500; // 要进入的目标对象指针
static constexpr int kLocationOff   = 0x9C;  // 3 x int32 lepton，1 格 = 256
static constexpr int kLeptonPerCell = 256;
static constexpr int kDestA         = 0x5A0;
static constexpr int kDestB         = 0x5A4;

static constexpr size_t kSelfReadable   = 0x680;
static constexpr size_t kTargetReadable = 0xB0;

// ---------------------------------------------------------------------------
struct Config {
    bool Enabled     = true;
    bool DryRun      = false;
    bool ClearAfter  = false;
    int  MaxCells    = 2;
    int  Verbose     = 1;
    int  LogPerSec   = 20;
    int  MaxLogLines = 0;
    char IniPath[MAX_PATH] = {};
};
static Config g_cfg;
static bool   g_inited = false;

static DWORD g_winStart = 0;
static int   g_winCount = 0;
static int   g_total    = 0;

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

static bool LogAllowed() {
    if (g_cfg.MaxLogLines > 0 && g_total >= g_cfg.MaxLogLines) return false;
    const DWORD now = GetTickCount();
    if (g_winStart == 0 || now - g_winStart >= 1000) {
        g_winStart = now;
        g_winCount = 0;
    }
    if (g_cfg.LogPerSec > 0 && g_winCount >= g_cfg.LogPerSec) return false;
    ++g_winCount;
    ++g_total;
    return true;
}

static void Log(const char* fmt, ...) {
    if (!g_cfg.Verbose) return;
    if (!LogAllowed()) return;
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
    g_cfg.Enabled     = GetPrivateProfileIntA(sec, "Enabled", 1, g_cfg.IniPath) != 0;
    g_cfg.DryRun      = GetPrivateProfileIntA(sec, "DryRun", 0, g_cfg.IniPath) != 0;
    g_cfg.ClearAfter  = GetPrivateProfileIntA(sec, "ClearAfter", 0, g_cfg.IniPath) != 0;
    g_cfg.MaxCells    = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose     = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    g_cfg.LogPerSec   = GetPrivateProfileIntA(sec, "LogPerSec", 20, g_cfg.IniPath);
    g_cfg.MaxLogLines = GetPrivateProfileIntA(sec, "MaxLogLines", 0, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;
    if (g_cfg.LogPerSec < 0) g_cfg.LogPerSec = 0;
    if (g_cfg.MaxLogLines < 0) g_cfg.MaxLogLines = 0;

    Log("init v21: Enabled=%d DryRun=%d ClearAfter=%d MaxCells=%d LogPerSec=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.DryRun, (int)g_cfg.ClearAfter,
        g_cfg.MaxCells, g_cfg.LogPerSec, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 可读性（跨 region 逐段确认）
// ---------------------------------------------------------------------------
static bool Readable(const void* p, size_t bytes) {
    if (!p || bytes == 0) return false;
    uintptr_t cur = reinterpret_cast<uintptr_t>(p);
    const uintptr_t end = cur + bytes;
    if (end < cur) return false;

    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & PAGE_NOACCESS) return false;
        if (mbi.Protect & PAGE_GUARD) return false;
        const uintptr_t regionEnd =
            reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

// 指针是否落在 PE 映像（.exe / .dll 映射区）而不是堆
static bool InImage(uintptr_t p) {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    return mbi.Type == MEM_IMAGE;
}

static DWORD ResumeWith(REGISTERS* R, bool flag) {
    R->EAX((R->EAX() & 0xFFFFFF00u) | (flag ? 1u : 0u));
    return kResumeAfterCall;
}

// ---------------------------------------------------------------------------
// hook：0x4D9427 的 call 0x70D8F0（this = ESI）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    if (!self) return ResumeWith(R, false);

    if (g_cfg.Enabled && g_cfg.MaxCells > 0 && Readable(reinterpret_cast<void*>(self), kSelfReadable)) {
        void* pRaw = *reinterpret_cast<void**>(self + kEnterTarget);
        if (pRaw && Readable(pRaw, kTargetReadable)) {
            const uintptr_t tgt = reinterpret_cast<uintptr_t>(pRaw);

            // 目标对象真伪：它的 vtable 必须落在模块映像里（堆上的残留指针会被排掉）
            const uintptr_t vt = *reinterpret_cast<uintptr_t*>(tgt);
            const bool vtableOk = InImage(vt);

            const int sx = *reinterpret_cast<int*>(self + kLocationOff);
            const int sy = *reinterpret_cast<int*>(self + kLocationOff + 4);
            const int tx = *reinterpret_cast<int*>(tgt + kLocationOff);
            const int ty = *reinterpret_cast<int*>(tgt + kLocationOff + 4);

            int dxl = sx - tx; if (dxl < 0) dxl = -dxl;
            int dyl = sy - ty; if (dyl < 0) dyl = -dyl;
            const int dx = dxl / kLeptonPerCell;
            const int dy = dyl / kLeptonPerCell;

            if (dx <= g_cfg.MaxCells && dy <= g_cfg.MaxCells) {
                if (!vtableOk) {
                    Log("skip: dx=%d dy=%d vt=%08X 不在映像内 tgt=%08X", dx, dy, (unsigned)vt, (unsigned)tgt);
                } else if (g_cfg.DryRun) {
                    Log("cand: dx=%d dy=%d (leptons %d/%d) lim=%d -> DryRun，不动引擎",
                        dx, dy, dxl, dyl, g_cfg.MaxCells);
                    // 落在下面走原版
                } else {
                    *reinterpret_cast<void**>(self + kEnterTarget) = nullptr;
                    if (g_cfg.ClearAfter) {
                        *reinterpret_cast<void**>(self + kDestA) = nullptr;
                        *reinterpret_cast<void**>(self + kDestB) = nullptr;
                    }
                    reinterpret_cast<void(__thiscall*)(void*, void*)>(kPassengersAdd)(
                        pRaw, reinterpret_cast<void*>(self));

                    Log("act: dx=%d dy=%d (leptons %d/%d) lim=%d -> 装载", dx, dy, dxl, dyl, g_cfg.MaxCells);
                    return kJumpTail;
                }
            } else {
                Log("walk: dx=%d dy=%d (leptons %d/%d) lim=%d -> 交给原版",
                    dx, dy, dxl, dyl, g_cfg.MaxCells);
            }
        }
    }

    const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
        reinterpret_cast<void*>(self));
    return ResumeWith(R, vanilla);
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v21 dll attached");
    }
    return TRUE;
}
