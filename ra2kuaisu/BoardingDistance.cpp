// ===========================================================================
//  BoardingDistance.cpp  (v16)
//  ---------------------------------------------------------------------------
//  v15 的日志里一条 `canenter=` / `force:` / `deny:` 都没有 —— 而 0x73A6E2
//  那条 jne 只要执行到就必然进回调（返回 1 会直接放行、非 1 会记一行），
//  所以结论只有一个：**第二处 hook 根本没装上**。
//  最可能的原因：Ares 有 1449 个 hook，0x73A6E2 早已被它改写成 E9 xx，
//  Syringe 在那条地址上装不进去。第一处 0x73A68F 一直有效（near/same 都在打）。
//
//  v16 放弃第二处 hook，把要绕的三段全部并在第一处（0x73A68F，42 字节）里做：
//
//      73a6b9  mov eax,[esi] / call [eax+0x84]     GetType
//      73a6c3  mov ecx,[eax+0x5e0] / test / jle     ← 载员上限 <= 0 就跳过
//      73a6d9  call [edx+0x278]                     CanEnter(0xF, 载具)
//      73a6df  cmp eax,1 / jne 0x73A796             ← 非 1 就“继续走”
//      73a6e8  ...                                  ← 允许进入，后面才是收人
//
//  新规则：
//      · 格距 > MaxCells            → 0x73A7D2（原版跳过）
//      · 格距 = 0（原版同格）        → 真调一次 Contains，然后 0x73A6B9 / 0x73A7D2
//      · 1 ≤ 格距 ≤ MaxCells        → 自查载员容量（[type+0x5E0] 上限、
//                                      [载具+0x114] 当前），有余量就跳 0x73A6E8
//                                      直接进“允许进入”，满载则回 0x73A7D2
//
//  放行后跑的仍是原版：0x70C610 → 清 0x8C/0xC4 → 0x70DE00 →
//  [载具+0x394] → 写 [乘客+0x11C]，不自己塞乘客表。
//
//  .inj 回到单行： 73A68F=BoardingDistance_OnCellCompare,2A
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
static constexpr uintptr_t kCellCmpSite = 0x0073A68F;
static constexpr uintptr_t kCellCmpCont = 0x0073A6B9; // 原版格比较之后（容量检查）
static constexpr uintptr_t kEnterPath   = 0x0073A6E8; // 跳过容量检查与 CanEnter，直接进“允许进入”
static constexpr uintptr_t kCellCmpSkip = 0x0073A7D2; // 原版“跳过”落点
static constexpr uintptr_t kContainsFn  = 0x0065AD50; // bool __thiscall(FootClass*, void*)

static constexpr int kLocationOff  = 0x9C;
static constexpr int kLeptonPerCell = 256;
static constexpr int kTypePtrOff   = 0x218;
static constexpr int kMaxPassOff   = 0x5E0;
static constexpr int kPassCountOff = 0x114;
static constexpr int kLinkCountOff = 0xE8;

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

    Log("init v16: Enabled=%d ForceEnter=%d MaxCells=%d ini=%s",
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

    const uintptr_t passenger = static_cast<uintptr_t>(R->EBP());
    const uintptr_t target    = static_cast<uintptr_t>(R->ESI());

    if (dx == 0 && dy == 0) {
        // 原版同格：Contains 照查，行为与原版一致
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

    if (!g_cfg.ForceEnter) {
        if (g_lines < 300) {
            ++g_lines;
            Log("near: dx=%d dy=%d lim=%d (ForceEnter=0，不强制)", dx, dy, g_cfg.MaxCells);
        }
        return kCellCmpCont;
    }

    // 放宽路径：跳过“容量检查 + CanEnter”，自己先对容量把关
    if (!Readable(reinterpret_cast<void*>(target), kPassCountOff + 4))
        return kCellCmpSkip;

    const uintptr_t type = Readable(reinterpret_cast<void*>(target + kTypePtrOff), 4)
        ? *reinterpret_cast<uintptr_t*>(target + kTypePtrOff) : 0;
    if (!type || !Readable(reinterpret_cast<void*>(type + kMaxPassOff), 4))
        return kCellCmpSkip;

    const int maxPass = *reinterpret_cast<int*>(type + kMaxPassOff);
    const int curPass = *reinterpret_cast<int*>(target + kPassCountOff);

    if (maxPass <= 0 || curPass >= maxPass) {
        if (g_lines < 300) {
            ++g_lines;
            Log("deny: dx=%d dy=%d 容量 %d/%d -> 原版跳过", dx, dy, curPass, maxPass);
        }
        return kCellCmpSkip;
    }

    if (g_lines < 300) {
        ++g_lines;
        Log("force: dx=%d dy=%d lim=%d 容量 %d/%d -> 直接进入", dx, dy, g_cfg.MaxCells, curPass, maxPass);
    }
    return kEnterPath;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v16 dll attached");
    }
    return TRUE;
}
