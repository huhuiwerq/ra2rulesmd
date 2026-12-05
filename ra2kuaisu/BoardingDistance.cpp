// ===========================================================================
//  BoardingDistance.cpp  (v24)
//  —— 试验方案 B：修改寻路目标坐标，让步兵停在 MaxCells 边界，再触发瞬移
//  ---------------------------------------------------------------------------
//  在 v23 的 walk 分支里，不直接返回原版，而是：
//  1. 计算载具周围 MaxCells 范围内的一个安全坐标（载具坐标 ± MaxCells 格）。
//  2. 把步兵的 +0x5A0 / +0x5A4（寻路目标坐标）改成这个新坐标。
//  3. 返回 false，让引擎按新目标继续寻路。
//  4. 步兵走到边界后，引擎会再次触发 Mission_Enter，此时距离 <= MaxCells，
//     TryBoard 命中，直接 AddPassenger 瞬移。
//
//  如果实测发现步兵乱跑或卡住，说明 +0x5A0 / +0x5A4 不是寻路目标坐标，
//  需要换方案 A（Hook FootClass::AI）。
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

static constexpr int kEnterTarget   = 0x500;
static constexpr int kLocationOff   = 0x9C;
static constexpr int kLeptonPerCell = 256;
static constexpr int kDestA         = 0x5A0;
static constexpr int kDestB         = 0x5A4;
static constexpr int kSelfTypeOff   = 0x218;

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

    Log("init v24: Enabled=%d DryRun=%d ClearAfter=%d MaxCells=%d LogPerSec=%d ini=%s",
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
//   verboseWalk = false 时，超范围不写日志（高频路径用）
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
        // ---- 方案 B：把寻路目标坐标改到载具周围 MaxCells 的边界 ----
        // 计算目标坐标（在载具坐标的基础上，向步兵方向偏移 MaxCells 格）
        int targetX = tx;
        int targetY = ty;
        if (sx > tx) targetX = tx + g_cfg.MaxCells * kLeptonPerCell;
        else if (sx < tx) targetX = tx - g_cfg.MaxCells * kLeptonPerCell;
        if (sy > ty) targetY = ty + g_cfg.MaxCells * kLeptonPerCell;
        else if (sy < ty) targetY = ty - g_cfg.MaxCells * kLeptonPerCell;

        // 写入步兵的寻路目标坐标（+0x5A0 / +0x5A4）
        *reinterpret_cast<int*>(self + kDestA) = targetX;
        *reinterpret_cast<int*>(self + kDestB) = targetY;

        if (verboseWalk) {
            Log("walk[%s]: dx=%d dy=%d (leptons %d/%d) lim=%d -> 改写目标到 (%d,%d)",
                src, dx, dy, dxl, dyl, g_cfg.MaxCells, targetX, targetY);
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
// hook 1：0x4D9427 —— call 0x70D8F0（无 link 分支，单选走这里）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    if (!self) return ResumeWith(R, false);

    if (TryBoard(self, "nolink", true)) return kJumpTail;

    const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
        reinterpret_cast<void*>(self));
    return ResumeWith(R, vanilla);
}

// ---------------------------------------------------------------------------
// hook 2：0x4D929B —— test eax,eax / jne 0x4D92B2 / mov ecx,[esi+0x218]（共 10 字节）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnLinkFetch)
{
    EnsureInit();

    const uintptr_t link = static_cast<uintptr_t>(R->EAX());
    const uintptr_t self = static_cast<uintptr_t>(R->ESI());

    if (link) {
        if (self && TryBoard(self, "link", false)) return kJumpTail;
        R->EAX(link);
        return kLinkBranch;
    }

    if (self && Readable(reinterpret_cast<void*>(self + kSelfTypeOff), 4))
        R->ECX(*reinterpret_cast<uint32_t*>(self + kSelfTypeOff));

    return kNoLinkBranch;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v24 dll attached");
    }
    return TRUE;
}
