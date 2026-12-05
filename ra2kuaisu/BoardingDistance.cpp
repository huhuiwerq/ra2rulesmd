// ===========================================================================
//  BoardingDistance.cpp  (v31)
//  —— 给日志加毫秒、自增序号与单位标识，用来查“谁先到、谁先上”
//  ---------------------------------------------------------------------------
//  用户现象（2026-12-05 20:27 日志，MaxCells=4，1 个步兵 + 几辆坦克）：
//      “所有坦克到达载具周围后，必须等步兵上车，其他坦克才能上；希望先到先上。”
//
//  先排除一个可能：**坦克不是“不归插件管”**。扫描 gamemd.exe 里所有引用
//  0x4D9290 的 vtable 槽，一共三处，第 144 槽全部指向它：
//      0x7E8C94  （FootClass 层的共享实现）
//      0x7EB058  = InfantryClass::AbsVTable（YRpp 实测值）
//      0x7F5C70  = UnitClass::AbsVTable（YRpp 实测值）
//  也就是说坦克与步兵共用同一个 Mission_Enter，我们那三处 hook 对坦克一样生效。
//
//  我们的判定本身没有排队概念：谁先进入 MaxCells 范围，谁就当场被装。所以
//  “必须等步兵”不可能是这里主动做的排序，只能从两处找：
//      a) 先到的单位在那一帧没能通过判定（目标解析失败 / CanEnter 返回非 1），
//         被交回原版，于是走去同格；而后到的恰好通过了 → 看起来像“后到先上”；
//      b) 引擎（Ares/要塞本身）在装载节奏上另有约束。
//
//  但旧日志看不出真实先后：时间只到秒，同一秒 20 条全挤在一起，而且 LogPerSec=20
//  会把行直接丢掉。v31 因此只改日志，不动任何判定逻辑：
//      · 时间戳加毫秒（`[20:27:27.412]`）；
//      · 每行带自增序号（`#37`），序号即真实发生顺序，被限流跳号也看得出来；
//      · 每行带单位标识 `esi=`（对象地址）与 `vt=`（vtable 地址，
//        0x7EB058=步兵、0x7F5C70=载具、0x7E8C94=其它 Foot）。
//  排查时把 ini 的 LogPerSec 设 0（不限），一次定向测试就能看清先后。
// ===========================================================================
//
//  Mission_Enter（0x4D9290）挂点：
//      4d9296  call 0x65AD30          ; 取 link（[this+0xE4] 数组第 0 项）
//      4d929b  85 c0 / 75 13 / 8b 8e 18 02 00 00   ← hook2，10 字节到 0x4D92A5
//      4d92a5  call 0x40DD70          ; 取 EnterTarget → 写 +0x500
//      4d92ac  je   0x4D9425          ; 无进入目标 → 空闲分支
//      4d92ed  8b 86 a4 05 00 00      ← hook3，6 字节到 0x4D92F3
//      4d9427  call 0x70D8F0          ← hook1，5 字节
//      4d946c  函数尾部
//
//  原版上车收尾 0x73A6E8（ebp=乘客、esi=载具），v29 起已照做标 ★ 的三步：
//      ★ 73a6f5  mov BYTE [ebp+0x8C],0
//      ★ 73a6fc  mov DWORD [ebp+0xC4],0
//        73a740  call [esi+0x394]     ; EnterTransport → 0x710670（★ 已调）
//      ★ 73a768  mov [ebp+0x11C],esi ; 乘客.Transporter = 载具
//
//  .inj 三行，长度均 ≥ 5：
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
static constexpr int kTransporter   = 0x11C;
static constexpr int kState8C       = 0x8C;
static constexpr int kStateC4       = 0xC4;
static constexpr int kCanEnterSlot  = 0x278;

static constexpr size_t kSelfReadable   = 0x680;
static constexpr size_t kTargetReadable = 0xB0;

static constexpr int kMissionEnterTransport = 0xF;

// ---------------------------------------------------------------------------
struct Config {
    bool Enabled       = true;
    bool DryRun        = false;
    bool ClearAfter    = false;
    bool CheckCanEnter = true;
    int  MaxCells      = 2;
    int  Verbose       = 1;
    int  LogPerSec     = 20;
    int  MaxLogLines   = 0;
    char IniPath[MAX_PATH] = {};
};
static Config g_cfg;
static bool   g_inited = false;

static DWORD g_winStart = 0;
static int   g_winCount = 0;
static int   g_total    = 0;
static LONG  g_seq      = 0;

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
    char line[560];
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] %s\r\n",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, text);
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

// 序号即真实发生顺序；被限流跳号也说明中间发生过别的
static void Log(const char* fmt, ...) {
    if (!g_cfg.Verbose) return;
    if (!LogAllowed()) return;
    char body[460];
    va_list ap; va_start(ap, fmt); vsnprintf(body, sizeof(body), fmt, ap); va_end(ap);
    char buf[520];
    snprintf(buf, sizeof(buf), "#%ld %s", InterlockedIncrement(&g_seq), body);
    RawLog(buf);
}

static void BeatOnce(volatile LONG* flag, const char* fmt, ...) {
    if (InterlockedExchange(flag, 1) != 0) return;
    char buf[320];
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
    g_cfg.Enabled       = GetPrivateProfileIntA(sec, "Enabled", 1, g_cfg.IniPath) != 0;
    g_cfg.DryRun        = GetPrivateProfileIntA(sec, "DryRun", 0, g_cfg.IniPath) != 0;
    g_cfg.ClearAfter    = GetPrivateProfileIntA(sec, "ClearAfter", 0, g_cfg.IniPath) != 0;
    g_cfg.CheckCanEnter = GetPrivateProfileIntA(sec, "CheckCanEnter", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxCells      = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose       = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    g_cfg.LogPerSec     = GetPrivateProfileIntA(sec, "LogPerSec", 20, g_cfg.IniPath);
    g_cfg.MaxLogLines   = GetPrivateProfileIntA(sec, "MaxLogLines", 0, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;
    if (g_cfg.LogPerSec < 0) g_cfg.LogPerSec = 0;
    if (g_cfg.MaxLogLines < 0) g_cfg.MaxLogLines = 0;

    Log("init v31: Enabled=%d DryRun=%d ClearAfter=%d CheckCanEnter=%d MaxCells=%d LogPerSec=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.DryRun, (int)g_cfg.ClearAfter,
        (int)g_cfg.CheckCanEnter, g_cfg.MaxCells, g_cfg.LogPerSec, g_cfg.IniPath);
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

static int QueryCanEnterF(uintptr_t tgt, uintptr_t self)
{
    const uintptr_t vt = *reinterpret_cast<uintptr_t*>(tgt);
    if (!vt || !Readable(reinterpret_cast<void*>(vt + kCanEnterSlot + 4), 4)) return -1;
    const uintptr_t fn = *reinterpret_cast<uintptr_t*>(vt + kCanEnterSlot);
    if (!fn || !InImage(fn)) return -1;
    return reinterpret_cast<int(__thiscall*)(void*, int, void*)>(fn)(
        reinterpret_cast<void*>(tgt), kMissionEnterTransport, reinterpret_cast<void*>(self));
}

static DWORD ResumeWith(REGISTERS* R, bool flag) {
    R->EAX((R->EAX() & 0xFFFFFF00u) | (flag ? 1u : 0u));
    return kResumeAfterCall;
}

// 单位自身 vtable，仅用于日志区分兵种：0x7EB058=步兵 0x7F5C70=载具 0x7E8C94=其它 Foot
static uintptr_t SelfVt(uintptr_t self) {
    if (!Readable(reinterpret_cast<void*>(self), 4)) return 0;
    return *reinterpret_cast<uintptr_t*>(self);
}

// ---------------------------------------------------------------------------
static bool TryBoard(uintptr_t self, const char* src, bool verboseWalk, uintptr_t linkHint)
{
    if (!g_cfg.Enabled || g_cfg.MaxCells <= 0) return false;
    if (!Readable(reinterpret_cast<void*>(self), kSelfReadable)) return false;

    const char* tsrc = "none";
    const uintptr_t tgt = ResolveTarget(self, linkHint, &tsrc);
    if (!tgt) {
        BeatOnce(&g_ntOnce, "notgt[%s]: +0x500/+0x5A4/link 都不是活对象 esi=%08X vt=%08X 500=%08X 5A4=%08X link=%08X",
                 src, (unsigned)self, (unsigned)SelfVt(self),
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
            Log("walk[%s|%s]: dx=%d dy=%d (leptons %d/%d) lim=%d tgt=%08X esi=%08X vt=%08X -> 交给原版",
                src, tsrc, dx, dy, dxl, dyl, g_cfg.MaxCells,
                (unsigned)tgt, (unsigned)self, (unsigned)SelfVt(self));
        }
        return false;
    }

    if (g_cfg.DryRun) {
        Log("cand[%s|%s]: dx=%d dy=%d (leptons %d/%d) lim=%d tgt=%08X esi=%08X vt=%08X -> DryRun",
            src, tsrc, dx, dy, dxl, dyl, g_cfg.MaxCells,
            (unsigned)tgt, (unsigned)self, (unsigned)SelfVt(self));
        return false;
    }

    if (g_cfg.CheckCanEnter) {
        const int can = QueryCanEnterF(tgt, self);
        if (can >= 0 && can != 1) {
            Log("deny[%s|%s]: CanEnter(0xF)=%d dx=%d dy=%d tgt=%08X esi=%08X vt=%08X -> 交给原版",
                src, tsrc, can, dx, dy, (unsigned)tgt,
                (unsigned)self, (unsigned)SelfVt(self));
            return false;
        }
    }

    if (!Readable(reinterpret_cast<void*>(tgt), kSelfReadable)) return false;

    *reinterpret_cast<uint8_t*>(self + kState8C) = 0;
    *reinterpret_cast<uint32_t*>(self + kStateC4) = 0;
    *reinterpret_cast<void**>(self + kEnterTarget) = nullptr;
    if (g_cfg.ClearAfter) {
        *reinterpret_cast<void**>(self + kDestA) = nullptr;
        *reinterpret_cast<void**>(self + kDestB) = nullptr;
    }

    reinterpret_cast<void(__thiscall*)(void*, void*)>(kPassengersAdd)(
        reinterpret_cast<void*>(tgt), reinterpret_cast<void*>(self));

    *reinterpret_cast<void**>(self + kTransporter) = reinterpret_cast<void*>(tgt);

    Log("act[%s|%s]: dx=%d dy=%d (leptons %d/%d) lim=%d tgt=%08X esi=%08X vt=%08X -> 装载",
        src, tsrc, dx, dy, dxl, dyl, g_cfg.MaxCells,
        (unsigned)tgt, (unsigned)self, (unsigned)SelfVt(self));
    return true;
}

// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbNolink, "hb[nolink]: first call (0x4D9427) esi=%08X vt=%08X",
             (unsigned)self, (unsigned)SelfVt(self));
    if (!self) return ResumeWith(R, false);

    if (TryBoard(self, "nolink", true, 0)) return kJumpTail;

    const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
        reinterpret_cast<void*>(self));
    return ResumeWith(R, vanilla);
}

// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnLinkFetch)
{
    EnsureInit();
    const uintptr_t link = static_cast<uintptr_t>(R->EAX());
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbLink, "hb[link]: first call (0x4D929B) eax=%08X esi=%08X vt=%08X",
             (unsigned)link, (unsigned)self, (unsigned)SelfVt(self));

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
EXPORT_FUNC(BoardingDistance_OnEnterAllowed)
{
    EnsureInit();
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    BeatOnce(&g_hbEnter, "hb[enter]: first call (0x4D92ED) esi=%08X vt=%08X",
             (unsigned)self, (unsigned)SelfVt(self));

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
        RawLog("load: BoardingDistance v31 dll attached");
    }
    return TRUE;
}
