// ===========================================================================
//  BoardingDistance.cpp  (v15)
//  ---------------------------------------------------------------------------
//  v14 实测：`near: dx=3 dy=1` 放行了，但单位过几秒又出现 `same: dx=0` ——
//  它还是走过去了。说明放行到 0x73A6B9 之后，还剩一道门：
//
//      73a6d9  push esi / push 0xf / mov ecx,ebp
//      73a6dc  call [edx+0x278]     CanEnter(0xF, 载具)
//      73a6df  cmp  eax,1
//      73a6e2  jne  0x73A796        ← 不是 1 就走“继续走”分支
//      73a6e8  ...                  ← 允许进入，后面才是真正的收人
//
//  `0x73A796` 那段正是 `SetDestination(0,1)` + `SetMission(5)`，也就是
//  “设定目的地、接着走” —— 与日志里“3 格放行后仍然走到同格”完全吻合。
//  所以 CanEnter 在 3 格时给了非 1，很可能是它内部也在看链路 / 同格。
//
//  v15 在 `0x73A6E2` 再挂一处（6 字节），规则：
//      · CanEnter 返回 1            → 走原版允许路径，不动
//      · 返回非 1 且 dx=dy=0        → 原版继续走（同格都进不去就是真实原因：满员 / 类型不允许）
//      · 返回非 1 且 1..MaxCells    → 先查载员容量，有余量才强制放行，否则同原版
//  放行之后仍然是原版那一串：0x70C610 / 清 0x8C、0xC4 / 0x70DE00 /
//  [载体+0x394] / 写 [乘客+0x11C] —— 不自己塞人。
//
//  ForceEnter=0 时本处只记录不改流程，用来做对照。
//
//  .inj 两行：
//      73A68F=BoardingDistance_OnCellCompare,2A
//      73A6E2=BoardingDistance_OnCanEnter,6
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
// 地址
// ---------------------------------------------------------------------------
static constexpr uintptr_t kCellCmpSite  = 0x0073A68F;
static constexpr uintptr_t kCellCmpCont  = 0x0073A6B9;
static constexpr uintptr_t kCellCmpSkip  = 0x0073A7D2;
static constexpr uintptr_t kContainsFn   = 0x0065AD50;

static constexpr uintptr_t kCanEnterSite = 0x0073A6E2; // jne 0x73A796 (6 字节)
static constexpr uintptr_t kCanEnterOk   = 0x0073A6E8; // 允许进入
static constexpr uintptr_t kCanEnterNo   = 0x0073A796; // 继续走过去

// ---------------------------------------------------------------------------
// 偏移
// ---------------------------------------------------------------------------
static constexpr int kLocationOff    = 0x9C;  // 3 x int32 lepton
static constexpr int kLeptonPerCell  = 256;
static constexpr int kTypePtrOff     = 0x218; // TechnoTypeClass*
static constexpr int kMaxPassOff     = 0x5E0; // TechnoTypeClass::Passengers
static constexpr int kPassCountOff   = 0x114; // PassengerList 计数
static constexpr int kLinkCountOff   = 0xE8;

// ---------------------------------------------------------------------------
struct Config {
    bool Enabled     = true;
    bool ForceEnter  = true;
    int  MaxCells    = 2;
    int  Verbose     = 1;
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
    g_cfg.Enabled    = GetPrivateProfileIntA(sec, "Enabled", 1, g_cfg.IniPath) != 0;
    g_cfg.ForceEnter = GetPrivateProfileIntA(sec, "ForceEnter", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxCells   = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose    = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;

    Log("init v15: Enabled=%d ForceEnter=%d MaxCells=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.ForceEnter, g_cfg.MaxCells, g_cfg.IniPath);
}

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

// 两个对象的格距（lepton → 格）
static void CellDelta(uintptr_t a, uintptr_t b, int& dx, int& dy) {
    dx = dy = 0;
    if (!Readable(reinterpret_cast<void*>(a + kLocationOff), 8)) return;
    if (!Readable(reinterpret_cast<void*>(b + kLocationOff), 8)) return;
    const int ax = *reinterpret_cast<int*>(a + kLocationOff);
    const int ay = *reinterpret_cast<int*>(a + kLocationOff + 4);
    const int bx = *reinterpret_cast<int*>(b + kLocationOff);
    const int by = *reinterpret_cast<int*>(b + kLocationOff + 4);
    int rx = ax - bx; if (rx < 0) rx = -rx;
    int ry = ay - by; if (ry < 0) ry = -ry;
    dx = rx / kLeptonPerCell;
    dy = ry / kLeptonPerCell;
}

// ---------------------------------------------------------------------------
// hook 1：0x73A68F 起 42 字节（格相等 + Contains 两道门）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnCellCompare)
{
    EnsureInit();

    const uintptr_t pa = static_cast<uintptr_t>(R->EAX());
    const uintptr_t pb = static_cast<uintptr_t>(R->EDI());

    if (!Readable(reinterpret_cast<void*>(pa), 4) || !Readable(reinterpret_cast<void*>(pb), 4))
        return kCellCmpSkip;

    const int ax = *reinterpret_cast<short*>(pa);
    const int ay = *reinterpret_cast<short*>(pa + 2);
    const int bx = *reinterpret_cast<short*>(pb);
    const int by = *reinterpret_cast<short*>(pb + 2);

    int dx = ax - bx; if (dx < 0) dx = -dx;
    int dy = ay - by; if (dy < 0) dy = -dy;

    if (!g_cfg.Enabled || dx > g_cfg.MaxCells || dy > g_cfg.MaxCells)
        return kCellCmpSkip;

    if (dx == 0 && dy == 0) {
        const uintptr_t passenger = static_cast<uintptr_t>(R->EBP());
        const uintptr_t target    = static_cast<uintptr_t>(R->ESI());
        if (!Readable(reinterpret_cast<void*>(passenger), kLinkCountOff + 4)
         || !Readable(reinterpret_cast<void*>(target), 4))
            return kCellCmpSkip;

        const bool has = reinterpret_cast<char(__thiscall*)(void*, void*)>(kContainsFn)(
            reinterpret_cast<void*>(passenger), reinterpret_cast<void*>(target)) != 0;

        if (g_lines < 300) {
            ++g_lines;
            Log("same: dx=0 dy=0 link=%d -> %s", (int)has, has ? "继续" : "原版跳过");
        }
        return has ? kCellCmpCont : kCellCmpSkip;
    }

    if (g_lines < 300) {
        ++g_lines;
        Log("near: dx=%d dy=%d lim=%d -> 放宽（跳过 link 校验）", dx, dy, g_cfg.MaxCells);
    }
    return kCellCmpCont;
}

// ---------------------------------------------------------------------------
// hook 2：0x73A6E2 的 jne（CanEnter 结果判定）
//   EAX = CanEnter 返回值；EBP = 乘客；ESI = 载具
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnCanEnter)
{
    EnsureInit();

    const int canEnter = static_cast<int>(R->EAX());
    if (canEnter == 1) return kCanEnterOk;

    const uintptr_t passenger = static_cast<uintptr_t>(R->EBP());
    const uintptr_t target    = static_cast<uintptr_t>(R->ESI());

    if (!g_cfg.Enabled || !g_cfg.ForceEnter) {
        if (g_lines < 300) {
            ++g_lines;
            Log("canenter=%d (ForceEnter=%d) -> 原版继续走", canEnter, (int)g_cfg.ForceEnter);
        }
        return kCanEnterNo;
    }

    if (!Readable(reinterpret_cast<void*>(target), kPassCountOff + 4)) return kCanEnterNo;

    int dx = 0, dy = 0;
    CellDelta(passenger, target, dx, dy);

    if (dx == 0 && dy == 0) {
        if (g_lines < 300) {
            ++g_lines;
            Log("canenter=%d 同格仍拒 -> 真实原因（满员/类型），交回原版", canEnter);
        }
        return kCanEnterNo;
    }

    if (dx > g_cfg.MaxCells || dy > g_cfg.MaxCells) {
        if (g_lines < 300) {
            ++g_lines;
            Log("canenter=%d dx=%d dy=%d 超范围 -> 原版继续走", canEnter, dx, dy);
        }
        return kCanEnterNo;
    }

    // 载员容量检查：满载就不放行，避免越装
    const uintptr_t type = Readable(reinterpret_cast<void*>(target + kTypePtrOff), 4)
        ? *reinterpret_cast<uintptr_t*>(target + kTypePtrOff) : 0;
    if (!type || !Readable(reinterpret_cast<void*>(type + kMaxPassOff), 4))
        return kCanEnterNo;

    const int maxPass = *reinterpret_cast<int*>(type + kMaxPassOff);
    const int curPass = *reinterpret_cast<int*>(target + kPassCountOff);

    if (maxPass <= 0 || curPass >= maxPass) {
        if (g_lines < 300) {
            ++g_lines;
            Log("deny: canenter=%d dx=%d dy=%d 容量 %d/%d 已满", canEnter, dx, dy, curPass, maxPass);
        }
        return kCanEnterNo;
    }

    if (g_lines < 300) {
        ++g_lines;
        Log("force: canenter=%d dx=%d dy=%d 容量 %d/%d -> 放行进入", canEnter, dx, dy, curPass, maxPass);
    }
    return kCanEnterOk;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v15 dll attached");
    }
    return TRUE;
}
