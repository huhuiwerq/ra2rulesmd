// ===========================================================================
//  BoardingDistance.cpp  (v22)
//  —— 补上多选场景：0x4D9427 只覆盖“无 link”分支，多选走的是“有 link”分支
//  ---------------------------------------------------------------------------
//  用户实测反馈：
//      「框选的全部是走到载具旁边才进入，单选的可以瞬间进入」
//
//  原因很清楚。Mission_Enter（0x4D9290）开头是这样分叉的：
//
//      4d9294  push 0x0
//      4d9296  call 0x65AD30          ; 取 [this+0xE4] 链路数组的第 0 项
//      4d929b  test eax,eax
//      4d929d  jne  0x4D92B2          ; 有 link → 这里
//      4d929f  mov  ecx,[esi+0x218]   ; 没有 link → 查类型
//      4d92a5  call 0x40DD70
//      ...
//      4d9425  mov  ecx,esi
//      4d9427  call 0x70D8F0          ; ← v21 挂的就是这里
//
//  单选时单位身上没有 link，走到 0x4D9427；多选时引擎给每个单位都建了 link，
//  于是走 0x4D92B2，v21 的 hook 根本碰不到它们 —— 所以还是老老实实走过去。
//
//  v22 再挂一处：0x4D92BF（有 link 分支里刚拿到 QueryCanEnter 结果的时刻）
//
//      b2  mov edx,[esi] / push eax / push 0xe / mov ecx,esi
//      b9  call [edx+0x278]           CanEnter(0xE, link)
//      bf  cmp  eax,1                  ← 挂这里
//      c2  je   0x4D92ED              ; 1 = 允许进入
//      c4  ...                        ; 否则走后面
//
//  这段只覆盖 `cmp` 与 `je` 两个指令（5 字节），**不涉及 push、不动栈**，
//  回调里按距离决定：够近就直接 0x710670 装载并跳 0x4D946C，不够就让引擎
//  按原来的 0x4D92ED 继续。
//
//  两处 hook 共用一套判定，逻辑完全一致；哪一处被 Ares 占掉都不会全废。
//
//  .inj 两行：
//      4D9427=BoardingDistance_OnMissionEnter,5
//      4D92BF=BoardingDistance_OnCanEnterLink,5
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
static constexpr uintptr_t kUpdateEnter     = 0x0070D8F0;
static constexpr uintptr_t kPassengersAdd   = 0x00710670;

static constexpr uintptr_t kNoLinkFallA     = 0x004D92C4; // CanEnter != 1 的落点
static constexpr uintptr_t kNoLinkFallB     = 0x004D92ED; // CanEnter == 1 的落点

static constexpr int kEnterTarget   = 0x500;
static constexpr int kLocationOff   = 0x9C;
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

    Log("init v22: Enabled=%d DryRun=%d ClearAfter=%d MaxCells=%d LogPerSec=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.DryRun, (int)g_cfg.ClearAfter,
        g_cfg.MaxCells, g_cfg.LogPerSec, g_cfg.IniPath);
}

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
// 共用判定：能装就直接装，返回 true 表示“已装载，调用方跳 kJumpTail”
//   src 只用于日志区分来源（"nolink" / "link"）
// ---------------------------------------------------------------------------
static bool TryBoard(uintptr_t self, const char* src)
{
    if (!g_cfg.Enabled || g_cfg.MaxCells <= 0) return false;
    if (!Readable(reinterpret_cast<void*>(self), kSelfReadable)) return false;

    void* pRaw = *reinterpret_cast<void**>(self + kEnterTarget);
    if (!pRaw || !Readable(pRaw, kTargetReadable)) return false;

    const uintptr_t tgt = reinterpret_cast<uintptr_t>(pRaw);
    const uintptr_t vt  = *reinterpret_cast<uintptr_t*>(tgt);
    if (!InImage(vt)) {
        Log("skip[%s]: vt=%08X 不在映像内 tgt=%08X", src, (unsigned)vt, (unsigned)tgt);
        return false;
    }

    const int sx = *reinterpret_cast<int*>(self + kLocationOff);
    const int sy = *reinterpret_cast<int*>(self + kLocationOff + 4);
    const int tx = *reinterpret_cast<int*>(tgt + kLocationOff);
    const int ty = *reinterpret_cast<int*>(tgt + kLocationOff + 4);

    int dxl = sx - tx; if (dxl < 0) dxl = -dxl;
    int dyl = sy - ty; if (dyl < 0) dyl = -dyl;
    const int dx = dxl / kLeptonPerCell;
    const int dy = dyl / kLeptonPerCell;

    if (dx > g_cfg.MaxCells || dy > g_cfg.MaxCells) {
        Log("walk[%s]: dx=%d dy=%d (leptons %d/%d) lim=%d -> 交给原版",
            src, dx, dy, dxl, dyl, g_cfg.MaxCells);
        return false;
    }

    if (g_cfg.DryRun) {
        Log("cand[%s]: dx=%d dy=%d (leptons %d/%d) lim=%d -> DryRun，不动引擎",
            src, dx, dy, dxl, dyl, g_cfg.MaxCells);
        return false;
    }

    *reinterpret_cast<void**>(self + kEnterTarget) = nullptr;
    if (g_cfg.ClearAfter) {
        *reinterpret_cast<void**>(self + kDestA) = nullptr;
        *reinterpret_cast<void**>(self + kDestB) = nullptr;
    }
    reinterpret_cast<void(__thiscall*)(void*, void*)>(kPassengersAdd)(
        pRaw, reinterpret_cast<void*>(self));

    Log("act[%s]: dx=%d dy=%d (leptons %d/%d) lim=%d -> 装载", src, dx, dy, dxl, dyl, g_cfg.MaxCells);
    return true;
}

// ---------------------------------------------------------------------------
// hook 1：0x4D9427 —— call 0x70D8F0（无 link 分支，单选走这里）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    if (!self) return ResumeWith(R, false);

    if (TryBoard(self, "nolink")) return kJumpTail;

    const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
        reinterpret_cast<void*>(self));
    return ResumeWith(R, vanilla);
}

// ---------------------------------------------------------------------------
// hook 2：0x4D92BF —— cmp eax,1 / je 0x4D92ED（有 link 分支，多选走这里）
//   EAX = CanEnter(0xE, link) 的结果
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnCanEnterLink)
{
    EnsureInit();

    if (static_cast<int>(R->EAX()) != 1) return kNoLinkFallA; // 原版 fallthrough

    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    if (self && TryBoard(self, "link")) return kJumpTail;

    return kNoLinkFallB; // 原版 je 的目标
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v22 dll attached");
    }
    return TRUE;
}
