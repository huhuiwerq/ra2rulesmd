// ===========================================================================
//  BoardingDistance.cpp  (v29)
//  —— ① link 提到最优先 ② 合并重复日志 ③ 补齐上车后的 Transporter / 状态清理
//  ---------------------------------------------------------------------------
//  v28 实测（2026-12-05 18:24）：框选已打通 —— `walk[link|destination]` 从 dx=10
//  逐秒降到 dx=7，随后 `act[link|destination] dx=5/4/2/1 -> 装载`，四批均如此。
//  但留下两个问题：
//
//  (1) 目标取错的风险
//      `walk[enter|destination]: dx=130 dy=145 tgt=1966E040` 而同一帧 link=1A4C41D0
//      —— Destination 并不总是“要进的载具”，它只是寻路终点。v28 里 destination
//      排在 link 前面，万一 destination 恰好是 5 格内的另一个对象，就会装错载体。
//      v29 把顺序改成 **link → enterTarget → destination**：link 是 0x65AD30 返回的
//      `[this+0xE4][0]`，是引擎自己认定的“当前进入目标”，语义最硬。
//
//  (2) 日志成对重复
//      同一兵同一帧既过 0x4D929B 又过 0x4D92ED，两处都判超限 → walk[link|…] 与
//      walk[enter|…] 各打一行。v29 让 hook3 不记 walk（它只是 link 分支的后续步骤），
//      只留 hook1（无 link）与 hook2（有 link）各一行。
//
//  (3) 放出坦克时被吐回“原先上车的位置”
//      反汇编 0x73A6E8（原版上车之后的完整收尾，ebp=乘客、esi=载具）：
//          73a6e8  push 0 / ecx=ebp / call 0x70C610
//          73a6f5  mov BYTE [ebp+0x8C],0
//          73a6fc  mov DWORD [ebp+0xC4],0
//          73a706  push 0 / ecx=ebp / call 0x70DE00
//          73a70f  push 0 / ecx=ebp / call 0x70DDD0
//          73a740  call [esi+0x394]        ; EnterTransport(乘客)，内部 0x710670
//          73a768  mov [ebp+0x11C],esi     ; ★ 乘客.Transporter = 载具
//          73a77c  call 0x710550           ; 仅当 [type+0x5E4] 非 0
//
//      v20 起我们只调了 `0x710670`（PassengerList::Add），**没写 `[乘客+0x11C]`**，
//      乘客因此不知道自己挂在哪辆车上；放出时引擎只能按乘客自己的旧坐标放人，
//      于是全都吐回当初上车的位置。
//
//      v29 在 Add 之后补写 `[self+0x11C] = 目标载具`，并按原版顺序清 `+0x8C`（byte）
//      与 `+0xC4`（dword）。这三步都是原版同位置会做的事，不改语义。
//
//  仍不做的：0x70C610 / 0x70DE00 / 0x70DDD0 / 0x471FF0 / [eax+0xD4] / 0x710550
//  —— 它们与“放出位置”无关，且需要正确的任务/寄主状态，贸然调用风险大于收益。
//  如果补完 +0x11C 后放出位置仍然不对，再从这几个里逐个试。
// ===========================================================================
//
//  Mission_Enter（0x4D9290）挂点：
//      4d9296  call 0x65AD30          ; 取 link（[this+0xE4] 数组第 0 项）
//      4d929b  85 c0 / 75 13 / 8b 8e 18 02 00 00   ← hook2，10 字节到 0x4D92A5
//      4d92a5  call 0x40DD70          ; 取 EnterTarget → 写 +0x500
//      4d92ac  je   0x4D9425          ; 无进入目标 → 空闲分支
//      4d92c2  je   0x4D92ED / 4d92cc jne 0x4D92ED ; CanEnter 允许的两条入口
//      4d92ed  8b 86 a4 05 00 00      ← hook3，6 字节到 0x4D92F3
//      4d9427  call 0x70D8F0          ← hook1，5 字节
//      4d946c  函数尾部
//
//  .inj 三行，长度均 ≥ 5（Syringe 写 jmp rel32 至少需 5 字节）：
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

static constexpr uintptr_t kLinkBranch      = 0x004D92B2;
static constexpr uintptr_t kNoLinkBranch    = 0x004D92A5;
static constexpr uintptr_t kEnterAllowed    = 0x004D92F3;

// ---------------------------------------------------------------------------
// 偏移
// ---------------------------------------------------------------------------
static constexpr int kEnterTarget   = 0x500;
static constexpr int kSelfTypeOff   = 0x218;
static constexpr int kLocationOff   = 0x9C;
static constexpr int kLeptonPerCell = 256;
static constexpr int kDestA         = 0x5A0;
static constexpr int kDestB         = 0x5A4;
static constexpr int kTransporter   = 0x11C;   // ★ 乘客.Transporter，原版 0x73A768 写它
static constexpr int kState8C       = 0x8C;    // 原版 0x73A6F5 清 byte
static constexpr int kStateC4       = 0xC4;    // 原版 0x73A6FC 清 dword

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

static void BeatOnce(volatile LONG* flag, const char* fmt, ...) {
    if (InterlockedExchange(flag, 1) != 0) return;
    char buf[300];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    RawLog(buf);
}
static volatile LONG g_hbNolink = 0;
static volatile LONG g_hbLink   = 0;
static volatile LONG g_hbEnter  = 0;
static volatile LONG g_ntOnce   = 0;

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

    Log("init v29: Enabled=%d DryRun=%d ClearAfter=%d MaxCells=%d LogPerSec=%d ini=%s",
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

static bool IsLiveObj(uintptr_t p, uintptr_t self) {
    if (!p || p == self) return false;
    if (!Readable(reinterpret_cast<void*>(p), kTargetReadable)) return false;
    const uintptr_t vt = *reinterpret_cast<uintptr_t*>(p);
    return vt && InImage(vt);
}

// 目标优先级：link（引擎认定的进入目标）→ EnterTarget → Destination
static uintptr_t ResolveTarget(uintptr_t self, uintptr_t linkHint, const char** srcOut)
{
    if (IsLiveObj(linkHint, self)) { *srcOut = "link"; return linkHint; }

    const uintptr_t enterTarget = *reinterpret_cast<uintptr_t*>(self + kEnterTarget);
    if (IsLiveObj(enterTarget, self)) { *srcOut = "enterTarget"; return enterTarget; }

    const uintptr_t dest = *reinterpret_cast<uintptr_t*>(self + kDestB);
    if (IsLiveObj(dest, self)) { *srcOut = "destination"; return dest; }

    *srcOut = "none";
    return 0;
}

static DWORD ResumeWith(REGISTERS* R, bool flag) {
    R->EAX((R->EAX() & 0xFFFFFF00u) | (flag ? 1u : 0u));
    return kResumeAfterCall;
}

// ---------------------------------------------------------------------------
static bool TryBoard(uintptr_t self, const char* src, bool verboseWalk, uintptr_t linkHint)
{
    if (!g_cfg.Enabled || g_cfg.MaxCells <= 0) return false;
    if (!Readable(reinterpret_cast<void*>(self), kSelfReadable)) return false;

    const char* tsrc = "none";
    const uintptr_t tgt = ResolveTarget(self, linkHint, &tsrc);
    if (!tgt) {
        BeatOnce(&g_ntOnce, "notgt[%s]: +0x500/+0x5A4/link 都不是活对象 esi=%08X 500=%08X 5A4=%08X link=%08X",
                 src, (unsigned)self,
                 (unsigned)*reinterpret_cast<uint32_t*>(self + kEnterTarget),
                 (unsigned)*reinterpret_cast<uint32_t*>(self + kDestB),
                 (unsigned)linkHint);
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
            Log("walk[%s|%s]: dx=%d dy=%d (leptons %d/%d) lim=%d tgt=%08X -> 交给原版",
                src, tsrc, dx, dy, dxl, dyl, g_cfg.MaxCells, (unsigned)tgt);
        }
        return false;
    }

    if (g_cfg.DryRun) {
        Log("cand[%s|%s]: dx=%d dy=%d (leptons %d/%d) lim=%d tgt=%08X -> DryRun，不动引擎",
            src, tsrc, dx, dy, dxl, dyl, g_cfg.MaxCells, (unsigned)tgt);
        return false;
    }

    if (!Readable(reinterpret_cast<void*>(tgt), kSelfReadable)) return false;

    // 按 0x73A6E8 的原版顺序：先清状态，再入乘客表，最后写 Transporter
    *reinterpret_cast<uint8_t*>(self + kState8C) = 0;
    *reinterpret_cast<uint32_t*>(self + kStateC4) = 0;
    *reinterpret_cast<void**>(self + kEnterTarget) = nullptr;
    if (g_cfg.ClearAfter) {
        *reinterpret_cast<void**>(self + kDestA) = nullptr;
        *reinterpret_cast<void**>(self + kDestB) = nullptr;
    }

    reinterpret_cast<void(__thiscall*)(void*, void*)>(kPassengersAdd)(
        reinterpret_cast<void*>(tgt), reinterpret_cast<void*>(self));

    // ★ 原版 0x73A768 做的这一步：不写它，放出时会按乘客自己的旧坐标吐回去
    *reinterpret_cast<void**>(self + kTransporter) = reinterpret_cast<void*>(tgt);

    Log("act[%s|%s]: dx=%d dy=%d (leptons %d/%d) lim=%d tgt=%08X -> 装载(已写 Transporter)",
        src, tsrc, dx, dy, dxl, dyl, g_cfg.MaxCells, (unsigned)tgt);
    return true;
}

// ---------------------------------------------------------------------------
// hook 1：0x4D9427 —— call 0x70D8F0（空闲分支）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbNolink, "hb[nolink]: first call (0x4D9427) esi=%08X", (unsigned)self);
    if (!self) return ResumeWith(R, false);

    if (TryBoard(self, "nolink", true, 0)) return kJumpTail;

    const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
        reinterpret_cast<void*>(self));
    return ResumeWith(R, vanilla);
}

// ---------------------------------------------------------------------------
// hook 2：0x4D929B —— test eax,eax / jne 0x4D92B2 / mov ecx,[esi+0x218]（10 字节）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnLinkFetch)
{
    EnsureInit();
    const uintptr_t link = static_cast<uintptr_t>(R->EAX());
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbLink, "hb[link]: first call (0x4D929B) eax=%08X esi=%08X",
             (unsigned)link, (unsigned)self);

    if (link) {
        if (self && TryBoard(self, "link", true, link)) return kJumpTail;
        R->EAX(link);
        return kLinkBranch;
    }

    if (self && Readable(reinterpret_cast<void*>(self + kSelfTypeOff), 4))
        R->ECX(*reinterpret_cast<uint32_t*>(self + kSelfTypeOff));
    return kNoLinkBranch;
}

// ---------------------------------------------------------------------------
// hook 3：0x4D92ED —— mov eax,[esi+0x5a4]（6 字节）
//   verboseWalk=false：它只是 link 分支的后续步骤，超限不再重复记一行
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnEnterAllowed)
{
    EnsureInit();
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbEnter, "hb[enter]: first call (0x4D92ED) esi=%08X", (unsigned)self);

    uint32_t dest = 0;
    if (self && Readable(reinterpret_cast<void*>(self + kDestB), 4))
        dest = *reinterpret_cast<uint32_t*>(self + kDestB);

    R->EAX(dest);

    if (self && TryBoard(self, "enter", false, 0)) return kJumpTail;

    R->EAX(dest);
    return kEnterAllowed;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v29 dll attached");
    }
    return TRUE;
}
