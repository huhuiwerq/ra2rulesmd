// ===========================================================================
//  BoardingDistance.cpp  (v19)
//  ---------------------------------------------------------------------------
//  v18 的日志终于把问题钉死了：
//
//      range: dx=3 dy=1 lim=4 p=1791AAA8 t=178A76F0
//      deny: dx=3 dy=1 载员上限 0 <= 0 -> 原版跳过
//
//  也就是说 `[type+0x5E0]` 读出来是 0。**这个偏移是我猜的，猜错了。**
//  真正的载员上限在 `[type+0x564]` —— 依据是原版 EnterTransport：
//
//      71068f  call [eax+0x84]              GetType
//      710695  cmp  DWORD PTR [eax+0x564],0xffffffff
//      71069c  je   0x7106d5                ← 0xFFFFFFFF 表示“这车不能载人”
//      7106c8  mov  ecx,[eax+0x564]
//      7106d0  call 0x750e20
//
//  拿 `-1` 当“不能载人”的哨兵值，这是载员相关字段的典型写法，0x5E0 则不是
//  （它恰好为 0，于是我们把每一辆能载人的车都判成了“不载人”）。
//
//  v19 改动：
//    · 载员上限改读 `[type+0x564]`，`<= 0` 视为不能载人（与原版哨兵一致）
//    · 日志同时打印 `m564` 与 `m5E0` 两个值，以及载具的 WhatAmI，
//      万一 0x564 也不对，一眼就能看出来
//    · 其余落点语义与 v18 完全一致（满载 → 0x73A796，上限不可用 → 0x73A7D2）
//
//  落点映射（不变）：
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
//  「载具类型能否装该兵种」「Ares 在 CanEnter 上追加的条件」「CanEnter 内部
//  其它检查」不再由引擎裁决。仍有效：格距、载具存在性、载员上限、当前载人数。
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
static constexpr int       kWhatAmISlot  = 0x184;  // vtable+0x184 → WhatAmI()

// ---------------------------------------------------------------------------
// 偏移
// ---------------------------------------------------------------------------
static constexpr int kLocationOff   = 0x9C;
static constexpr int kLeptonPerCell = 256;
static constexpr int kMaxPassOff    = 0x564;  // TechnoTypeClass::MaxPassengers（-1 = 不载人）
static constexpr int kAlt5E0Off     = 0x5E0;  // 仅用于日志，对照 v18 的错误偏移
static constexpr int kPassCountOff  = 0x114;  // PassengerList 计数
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

    Log("init v19: Enabled=%d ForceEnter=%d MaxCells=%d LogPerSec=%d MaxLogLines=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.ForceEnter, g_cfg.MaxCells,
        g_cfg.LogPerSec, g_cfg.MaxLogLines, g_cfg.IniPath);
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

// vtable 虚调用：先确认槽位里的函数地址确实在模块映像内，再调
static uintptr_t CallSlot(uintptr_t obj, int slot) {
    if (!Readable(reinterpret_cast<void*>(obj), 4)) return 0;
    const uintptr_t vt = *reinterpret_cast<uintptr_t*>(obj);
    if (!Readable(reinterpret_cast<void*>(vt + slot), 4)) return 0;
    const uintptr_t fn = *reinterpret_cast<uintptr_t*>(vt + slot);
    if (!InImage(fn)) return 0;
    return reinterpret_cast<uintptr_t(__thiscall*)(void*)>(fn)(reinterpret_cast<void*>(obj));
}

// ---------------------------------------------------------------------------
// hook：0x73A68F 起 42 字节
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

    if (!g_cfg.ForceEnter) {
        Log("near: dx=%d dy=%d (ForceEnter=0，不强制)", dx, dy);
        return kCellCmpCont;
    }

    if (!Readable(reinterpret_cast<void*>(target), kPassCountOff + 4)) {
        Log("chk: target unreadable t=%08X", (unsigned)target);
        return kCellCmpSkip;
    }

    const uintptr_t typePtr = CallSlot(target, kGetTypeSlot);
    if (!typePtr || !Readable(reinterpret_cast<void*>(typePtr), kMaxPassOff + 4)) {
        Log("chk: type invalid t=%08X type=%08X", (unsigned)target, (unsigned)typePtr);
        return kCellCmpSkip;
    }

    const int maxPass  = *reinterpret_cast<int*>(typePtr + kMaxPassOff);
    const int alt5E0   = *reinterpret_cast<int*>(typePtr + kAlt5E0Off);
    const uintptr_t what = CallSlot(target, kWhatAmISlot);
    const int curPass  = *reinterpret_cast<int*>(target + kPassCountOff);

    Log("range: dx=%d dy=%d lim=%d what=%u m564=%d m5E0=%d cur=%d p=%08X t=%08X",
        dx, dy, g_cfg.MaxCells, (unsigned)what, maxPass, alt5E0, curPass,
        (unsigned)passenger, (unsigned)target);

    if (maxPass <= 0) {
        Log("deny: dx=%d dy=%d 载员上限 m564=%d -> 原版跳过", dx, dy, maxPass);
        return kCellCmpSkip;
    }

    if (curPass >= maxPass) {
        Log("deny: dx=%d dy=%d 容量 %d/%d 已满 -> 继续走", dx, dy, curPass, maxPass);
        return kCanEnterFail;
    }

    Log("force: dx=%d dy=%d lim=%d 容量 %d/%d -> 直接进入", dx, dy, g_cfg.MaxCells, curPass, maxPass);
    return kEnterPath;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v19 dll attached");
    }
    return TRUE;
}
