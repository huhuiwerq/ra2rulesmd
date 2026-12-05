// ===========================================================================
//  BoardingDistance.cpp  (v18)
//  —— 诊断可见性修复版（功能逻辑同 v17，补掉全部静默返回）
//  ---------------------------------------------------------------------------
//  v17 实测（MaxCells=4，10:57–10:58）：日志里 5 条全是 `same: dx=0`，
//  一条 `force:` / `deny:` 都没有。而 v14 在同样的 hook 上确实打出过
//  `near: dx=3 dy=1`，说明 1–4 格的情形**是会走到回调的**，只是被 v17 里
//  那几个“静默 return”拦掉了 —— 这些点一行日志都不打，等于把证据吞了。
//
//  最可疑的一处是容量检查：v17 用 `[载具+0x218]` 当 TechnoType 指针，再读
//  `[type+0x5E0]`。原版这段其实是 `mov eax,[esi] / call [eax+0x84]` 走虚函数
//  取类型（0x73A6B9–0x73A6C3），也就是说 0x218 只是我早先的推断，未必对。
//  一旦它不是类型指针，`Readable(type+0x5E4)` 就失败 → 静默跳过，症状与日志
//  完全吻合。
//
//  v18 两处改动：
//    1. 取类型改用引擎自己的做法：读 vtable → 调 [vtable+0x84]（GetType），
//       并先用 MEM_IMAGE 校验该虚函数地址确实在模块映像内，避免踩垃圾 vtable。
//    2. **每一个**提前 return 都带一条原因日志（chk: / deny: / force:），
//       并在距离进入范围时先打一条 `range:`，确保“为什么没进 force 分支”
//       在日志里必有痕迹。
//
//  落点语义严格沿用 v17（已按评审整改）：
//    ┌────────────────────────────────┬───────────────┬──────────────────────────────┐
//    │ 情况                            │ 落点           │ 依据                          │
//    ├────────────────────────────────┼───────────────┼──────────────────────────────┤
//    │ 格距 > MaxCells                 │ 0x73A7D2      │ 原版 0x73A695 / 0x73A6A3 jne  │
//    │ 格距 = 0，Contains 为真         │ 0x73A6B9      │ 原版格比较通过后                │
//    │ 格距 = 0，Contains 为假         │ 0x73A7D2      │ 原版 0x73A6B1 test / 0x73A6B3 je│
//    │ 1..MaxCells，载员上限 <= 0      │ 0x73A7D2      │ 原版 0x73A6CB jle 0x73A7D2     │
//    │ 1..MaxCells，已满载             │ 0x73A796      │ 原版由 CanEnter 返非 1 → 0x73A6E2│
//    │ 1..MaxCells，有余量             │ 0x73A6E8      │ 原版 CanEnter 返 1 → fallthrough│
//    └────────────────────────────────┴───────────────┴──────────────────────────────┘
//
//  【ForceEnter=1 的副作用】格距 > 0 时跳过原版那次 CanEnter(0xF, 载具) 调用，
//  于是「载具类型能否装该兵种」「Ares 在 CanEnter 上追加的条件」「CanEnter
//  内部其它检查」都不再由引擎裁决。仍有效的约束：格距、载具存在性、
//  载员上限、当前载人数。若发现不该上的车也能上，把 ForceEnter 设为 0。
//
//  .inj 不变： 73A68F=BoardingDistance_OnCellCompare,2A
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
static constexpr uintptr_t kCellCmpSite  = 0x0073A68F;
static constexpr uintptr_t kCellCmpCont  = 0x0073A6B9;
static constexpr uintptr_t kEnterPath    = 0x0073A6E8;
static constexpr uintptr_t kCanEnterFail = 0x0073A796;
static constexpr uintptr_t kCellCmpSkip  = 0x0073A7D2;
static constexpr uintptr_t kContainsFn   = 0x0065AD50;
static constexpr int       kGetTypeSlot  = 0x84;   // vtable+0x84 → GetType()

// ---------------------------------------------------------------------------
// 偏移
// ---------------------------------------------------------------------------
static constexpr int kLocationOff   = 0x9C;
static constexpr int kLeptonPerCell = 256;
static constexpr int kMaxPassOff    = 0x5E0;
static constexpr int kPassCountOff  = 0x114;
static constexpr int kLinkCountOff  = 0xE8;

// ---------------------------------------------------------------------------
struct Config {
    bool Enabled     = true;
    bool ForceEnter  = true;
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
    g_cfg.ForceEnter  = GetPrivateProfileIntA(sec, "ForceEnter", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxCells    = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose     = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    g_cfg.LogPerSec   = GetPrivateProfileIntA(sec, "LogPerSec", 20, g_cfg.IniPath);
    g_cfg.MaxLogLines = GetPrivateProfileIntA(sec, "MaxLogLines", 0, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;
    if (g_cfg.LogPerSec < 0) g_cfg.LogPerSec = 0;
    if (g_cfg.MaxLogLines < 0) g_cfg.MaxLogLines = 0;

    Log("init v18: Enabled=%d ForceEnter=%d MaxCells=%d LogPerSec=%d MaxLogLines=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.ForceEnter, g_cfg.MaxCells,
        g_cfg.LogPerSec, g_cfg.MaxLogLines, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 可读性（跨 region 逐段确认）与映像校验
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

// 用引擎自己的方式取类型：读 vtable → 校验函数地址在映像内 → 调 [vtable+0x84]
static uintptr_t GetTypeViaVtable(uintptr_t obj) {
    if (!Readable(reinterpret_cast<void*>(obj), 4)) return 0;
    const uintptr_t vt = *reinterpret_cast<uintptr_t*>(obj);
    if (!Readable(reinterpret_cast<void*>(vt + kGetTypeSlot), 4)) return 0;
    const uintptr_t fn = *reinterpret_cast<uintptr_t*>(vt + kGetTypeSlot);
    if (!InImage(fn)) return 0;
    return reinterpret_cast<uintptr_t(__thiscall*)(void*)>(fn)(reinterpret_cast<void*>(obj));
}

// ---------------------------------------------------------------------------
// hook：0x73A68F 起 42 字节
//   EAX = 乘客格坐标指针，EDI = 载具格坐标指针，EBP = 乘客，ESI = 载具
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnCellCompare)
{
    EnsureInit();

    const uintptr_t pa = static_cast<uintptr_t>(R->EAX());
    const uintptr_t pb = static_cast<uintptr_t>(R->EDI());

    if (!Readable(reinterpret_cast<void*>(pa), 4) || !Readable(reinterpret_cast<void*>(pb), 4)) {
        Log("chk: cell ptr unreadable pa=%08X pb=%08X", (unsigned)pa, (unsigned)pb);
        return kCellCmpSkip;
    }

    const int ax = *reinterpret_cast<short*>(pa);
    const int ay = *reinterpret_cast<short*>(pa + 2);
    const int bx = *reinterpret_cast<short*>(pb);
    const int by = *reinterpret_cast<short*>(pb + 2);

    int dx = ax - bx; if (dx < 0) dx = -dx;
    int dy = ay - by; if (dy < 0) dy = -dy;

    if (!g_cfg.Enabled) return kCellCmpSkip;
    if (dx > g_cfg.MaxCells || dy > g_cfg.MaxCells) return kCellCmpSkip;

    const uintptr_t passenger = static_cast<uintptr_t>(R->EBP());
    const uintptr_t target    = static_cast<uintptr_t>(R->ESI());

    if (dx == 0 && dy == 0) {
        // 原版依据：0x73A6A9 push esi / 0x73A6AA mov ecx,ebp / 0x73A6AC call 0x65AD50
        // 即 Contains(this = EBP 乘客, arg = ESI 载具)，结果为假则 0x73A6B3 je 0x73A7D2
        if (!Readable(reinterpret_cast<void*>(passenger), kLinkCountOff + 4)
         || !Readable(reinterpret_cast<void*>(target), 4)) {
            Log("chk: same-path unreadable p=%08X t=%08X", (unsigned)passenger, (unsigned)target);
            return kCellCmpSkip;
        }

        const bool has = reinterpret_cast<char(__thiscall*)(void*, void*)>(kContainsFn)(
            reinterpret_cast<void*>(passenger), reinterpret_cast<void*>(target)) != 0;

        Log("same: dx=0 dy=0 link=%d -> %s", (int)has, has ? "继续" : "原版跳过");
        return has ? kCellCmpCont : kCellCmpSkip;
    }

    Log("range: dx=%d dy=%d lim=%d p=%08X t=%08X", dx, dy, g_cfg.MaxCells,
        (unsigned)passenger, (unsigned)target);

    if (!g_cfg.ForceEnter) {
        Log("near: dx=%d dy=%d (ForceEnter=0，不强制)", dx, dy);
        return kCellCmpCont;
    }

    if (!Readable(reinterpret_cast<void*>(target), kPassCountOff + 4)) {
        Log("chk: target unreadable t=%08X", (unsigned)target);
        return kCellCmpSkip;
    }

    const uintptr_t typePtr = GetTypeViaVtable(target);
    if (!typePtr || !Readable(reinterpret_cast<void*>(typePtr), kMaxPassOff + 4)) {
        Log("chk: type invalid t=%08X type=%08X", (unsigned)target, (unsigned)typePtr);
        return kCellCmpSkip;
    }

    const int maxPass = *reinterpret_cast<int*>(typePtr + kMaxPassOff);
    const int curPass = *reinterpret_cast<int*>(target + kPassCountOff);

    if (maxPass <= 0) {
        // 原版 0x73A6C9 test / 0x73A6CB jle 0x73A7D2
        Log("deny: dx=%d dy=%d 载员上限 %d <= 0 -> 原版跳过", dx, dy, maxPass);
        return kCellCmpSkip;
    }

    if (curPass >= maxPass) {
        // 原版满载由 CanEnter 返非 1 → 0x73A6E2 jne 0x73A796（继续走，不是放弃）
        Log("deny: dx=%d dy=%d 容量 %d/%d 已满 -> 继续走", dx, dy, curPass, maxPass);
        return kCanEnterFail;
    }

    Log("force: dx=%d dy=%d lim=%d 容量 %d/%d -> 直接进入", dx, dy, g_cfg.MaxCells, curPass, maxPass);
    return kEnterPath;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v18 dll attached");
    }
    return TRUE;
}