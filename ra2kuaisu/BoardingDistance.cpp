// ===========================================================================
//  BoardingDistance.cpp  (v14)
//  ---------------------------------------------------------------------------
//  v13 实测：`near: dx=3 dy=1` 出现了 4 次，但用户确认“还是得走到旁边” ——
//  说明放宽格相等比较只是过了第一关，后面还有一道门：
//
//      73a6a9  push esi
//      73a6aa  mov  ecx,ebp
//      73a6ac  call 0x65ad50        ; Contains(链路) —— 乘客的 link 表里有没有这辆车
//      73a6b1  test al,al
//      73a6b3  je   0x73a7d2        ; 没有 → 直接跳过，不收人
//
//  `0x65AD50` 是 `bool __thiscall(FootClass* this, void* pTarget)`，
//  遍历 `[this+0xE4]` 数组（长度 `[this+0xE8]`）找 `pTarget`。
//  原版只有“走到同一格”之后这条 link 才成立，所以 3 格时 Contains 必然为假。
//
//  v14 把覆盖范围从 26 字节扩到 42 字节（0x73A68F → 0x73A6B9），
//  用“格距 ≤ MaxCells”一并替换掉【格相等】和【Contains】两道门：
//      · dx = dy = 0（原版同格）：仍然真的调一次 0x65AD50，
//        结果跟原版完全一致（没 link 就照样跳过）→ MaxCells=0 时行为不变
//      · 1 ≤ 格距 ≤ MaxCells：跳过 Contains，直接进容量 / QueryCanEnter /
//        写 Transporter / 载具侧收人，全部原版
//
//  覆盖边界已核：全 .text 内没有任何 jmp/call 落在 0x73A6A0–0x73A6BD 区间，
//  42 字节又正好停在 `0x73A6B9: mov eax,[esi]` 的指令起点上，安全。
//
//  .inj： 73A68F=BoardingDistance_OnCellCompare,2A
//   0x73A6B9 = 继续（原版后续），0x73A7D2 = 原版“跳过”落点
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
// 地址（本机 gamemd 1.001 反汇编确认）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kCellCmpSite = 0x0073A68F; // 覆盖起点
static constexpr uintptr_t kCellCmpCont = 0x0073A6B9; // 放行：继续原版流程
static constexpr uintptr_t kCellCmpSkip = 0x0073A7D2; // 原版“跳过”落点
static constexpr uintptr_t kContainsFn  = 0x0065AD50; // bool __thiscall(FootClass*, void*)

static constexpr int kTransporterOff = 0x11C;
static constexpr int kLinkArrayOff   = 0xE4;
static constexpr int kLinkCountOff   = 0xE8;

// ---------------------------------------------------------------------------
struct Config {
    bool Enabled  = true;
    int  MaxCells = 2;
    int  Verbose  = 1;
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
    g_cfg.Enabled  = GetPrivateProfileIntA(sec, "Enabled", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxCells = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose  = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;

    Log("init v14: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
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
// hook：0x73A68F 起 42 字节
//   进入时 EAX = 乘客格坐标指针，EDI = 目标载具格坐标指针，EBP = 乘客对象，ESI = 载具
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
        // 原版同格路径：该过的 Contains 还是要过，行为与原版逐位一致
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
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v14 dll attached");
    }
    return TRUE;
}
