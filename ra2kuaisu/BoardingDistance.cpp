// ===========================================================================
//  BoardingDistance.cpp  (v27)
//  —— 修 v26 的挂点长度错误：Syringe 写 hook 至少要 5 字节
//  ---------------------------------------------------------------------------
//  v26 实测（2026-12-05 16:12，MaxCells=5）：
//      hb[nolink]: first call (0x4D9427) esi=19FEFDD0     ← 第一处正常
//      hb[link]   一条没有
//      hb[enter]  一条没有
//  而 0x4D929B 是**必经点**：0x4D9296 的 call 返回后就执行 test eax,eax，
//  执行顺序还在 0x4D9427 之前。所以 hb[nolink] 出现了、hb[link] 没有，
//  只能是那一处 hook 压根没装上。
//
//  原因在我自己身上：v26 把第二行长度从 A（10 字节）改成了 4。
//  Syringe 装 hook 的做法是在目标处写一条 `jmp rel32`，需要 5 个字节；
//  覆盖长度不足 5 时它无法写入跳转，这一行会被直接跳过（且不报错）。
//  第一行是 5、第三行是 6，都过得了这一关 —— 这也解释了为什么只有第二行是哑的。
//
//  v25 用 10 字节时也是零日志，但那时是**静默分支**造成的（link==0 走 kNoLinkBranch
//  不打日志、link!=0 超限也不打日志），两件事不是一回事，v26 才把它们分开。
//
//  v27 = v26 的心跳 + v25 的 10 字节覆盖：
//      · 第二行长度回到 A；
//      · 覆盖 test/jne/mov 三条（到 0x4D92A5），无 link 时跳到 0x4D92A5，
//        因为那条 `mov ecx,[esi+0x218]` 已被覆盖，必须由回调自己补写 ECX；
//      · 三条心跳保留，下次能直接看到 hb[link] 是否出现。
//
//  铁律：.inj 里每行的长度既不能小于 5，也必须正好落在指令边界上。
// ===========================================================================
//
//  Mission_Enter（0x4D9290）实际指令与三个挂点：
//
//      4d9290  push ecx
//      4d9291  push esi
//      4d9292  mov  esi,ecx
//      4d9294  push 0x0
//      4d9296  call 0x65AD30          ; 取 link（[this+0xE4] 数组第 0 项）
//      4d929b  85 c0        test eax,eax      ← hook2 覆盖 10 字节，到 0x4D92A5
//      4d929d  75 13        jne  0x4D92B2     （有 link 分支）
//      4d929f  8b 8e 18 02 00 00  mov ecx,[esi+0x218]  （被覆盖，回调补写）
//      4d92a5  call 0x40DD70          ; 取 EnterTarget
//      4d92aa  test eax,eax
//      4d92ac  je   0x4D9425          ; 无进入目标 → 空闲分支
//      4d92b2  mov  edx,[esi]         （有 link 分支起点）
//      4d92b4  push eax
//      4d92b5  push 0xe
//      4d92b7  mov  ecx,esi
//      4d92b9  call [edx+0x278]       ; CanEnter(0xE, link)
//      4d92bf  cmp  eax,1
//      4d92c2  je   0x4D92ED          ; ← 入口一：CanEnter 返回 1
//      4d92c4  mov  al,[esi+0x418]
//      4d92ca  test al,al
//      4d92cc  jne  0x4D92ED          ; ← 入口二：+0x418 标志非 0
//      4d92ce  ... call [eax+0x274](3) / call [edx+0x484](0,1) QueueMission
//      4d92e8  jmp  0x4D946C          （尾部）
//      4d92ed  8b 86 a4 05 00 00  mov eax,[esi+0x5a4]  ← hook3 覆盖 6 字节，到 0x4D92F3
//      4d92f3  85 c0        test eax,eax
//      ...
//      4d9425  ...（空闲分支，其中的 0x4D9427 处 call 0x70D8F0）
//      4d946c  ...（函数尾部）
//
//  .inj 三行（长度均为字节数、且都 ≥ 5）：
//      4D9427=BoardingDistance_OnMissionEnter,5
//      4D929B=BoardingDistance_OnLinkFetch,A
//      4D92ED=BoardingDistance_OnEnterAllowed,6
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
static constexpr uintptr_t kResumeAfterCall = 0x004D942C;
static constexpr uintptr_t kJumpTail        = 0x004D946C;
static constexpr uintptr_t kUpdateEnter     = 0x0070D8F0;
static constexpr uintptr_t kPassengersAdd   = 0x00710670;

static constexpr uintptr_t kLinkBranch      = 0x004D92B2; // 有 link 分支
static constexpr uintptr_t kNoLinkBranch    = 0x004D92A5; // 无 link：mov ecx,[esi+0x218] 由回调补写后跳这里
static constexpr uintptr_t kEnterAllowed    = 0x004D92F3; // mov eax,[esi+0x5a4] 的下一条

// ---------------------------------------------------------------------------
// 偏移
// ---------------------------------------------------------------------------
static constexpr int kEnterTarget   = 0x500;
static constexpr int kSelfTypeOff   = 0x218;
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

// 心跳：每次进程对每个 hook 只写一次，绕过限流。用来区分“没装上”和“装上了没走该分支”。
static void BeatOnce(volatile LONG* flag, const char* fmt, ...) {
    if (InterlockedExchange(flag, 1) != 0) return;
    char buf[300];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    RawLog(buf);
}
static volatile LONG g_hbNolink = 0;
static volatile LONG g_hbLink   = 0;
static volatile LONG g_hbEnter  = 0;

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

    Log("init v27: Enabled=%d DryRun=%d ClearAfter=%d MaxCells=%d LogPerSec=%d ini=%s",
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
static bool TryBoard(uintptr_t self, const char* src, bool verboseWalk)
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
        if (verboseWalk) {
            Log("walk[%s]: dx=%d dy=%d (leptons %d/%d) lim=%d -> 交给原版",
                src, dx, dy, dxl, dyl, g_cfg.MaxCells);
        }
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
// hook 1：0x4D9427 —— call 0x70D8F0（空闲分支，无进入目标）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbNolink, "hb[nolink]: first call (0x4D9427) esi=%08X", (unsigned)self);
    if (!self) return ResumeWith(R, false);

    if (TryBoard(self, "nolink", true)) return kJumpTail;

    const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
        reinterpret_cast<void*>(self));
    return ResumeWith(R, vanilla);
}

// ---------------------------------------------------------------------------
// hook 2：0x4D929B —— test eax,eax / jne 0x4D92B2 / mov ecx,[esi+0x218]（10 字节，到 0x4D92A5）
//   EAX = link（0x65AD30 的返回值）
//   link != 0 → 本插件判定；否则补写 ECX（那条 mov 已被覆盖）后跳 0x4D92A5
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnLinkFetch)
{
    EnsureInit();
    const uintptr_t link = static_cast<uintptr_t>(R->EAX());
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbLink, "hb[link]: first call (0x4D929B) eax=%08X esi=%08X",
             (unsigned)link, (unsigned)self);

    if (link) {
        if (self && TryBoard(self, "link", true)) return kJumpTail;
        R->EAX(link);          // 后面 0x4D92B4 的 push eax 要用 link
        return kLinkBranch;
    }

    // 无 link：补写被覆盖的 `mov ecx,[esi+0x218]`，然后接回 0x4D92A5
    if (self && Readable(reinterpret_cast<void*>(self + kSelfTypeOff), 4))
        R->ECX(*reinterpret_cast<uint32_t*>(self + kSelfTypeOff));
    return kNoLinkBranch;
}

// ---------------------------------------------------------------------------
// hook 3：0x4D92ED —— mov eax,[esi+0x5a4]（6 字节，到 0x4D92F3）
//   入口有两个：0x4D92C2（CanEnter 返回 1）与 0x4D92CC（+0x418 标志非 0）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnEnterAllowed)
{
    EnsureInit();
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbEnter, "hb[enter]: first call (0x4D92ED) esi=%08X", (unsigned)self);

    uint32_t dest = 0;
    if (self && Readable(reinterpret_cast<void*>(self + kDestB), 4))
        dest = *reinterpret_cast<uint32_t*>(self + kDestB);

    R->EAX(dest); // 重做被覆盖的 `mov eax,[esi+0x5a4]`

    if (self && TryBoard(self, "enter", true)) return kJumpTail;

    R->EAX(dest); // TryBoard 内调用过函数，恢复 EAX 供 0x4D92F3 的 test 使用
    return kEnterAllowed;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v27 dll attached");
    }
    return TRUE;
}
