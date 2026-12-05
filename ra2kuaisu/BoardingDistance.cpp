// ===========================================================================
//  BoardingDistance.cpp  (v13)
//  ---------------------------------------------------------------------------
//  前面十几版都在错的地方打转，这一版换到真正的判定处。
//
//  DryRun 已证明：我们不动引擎就不崩 → 崩因就是“自己把乘客塞进乘客表”。
//  而反汇编 0x73A640 这一段后，原版上车判定的真身露出来了：
//
//      73a640: mov  ecx,[esi+0x30]        ; 拿候选目标
//      73a643: call 0x40dd70              ; 过滤成可进入对象
//      73a648: mov  esi,eax               ; esi = 目标载具
//      73a64f: call [eax+0x184]           ; GetMission()
//      73a655: cmp  eax,0x7               ; 7 = Mission_Enter
//      73a658: jne  0x73a7d2              ; 不是进入任务 → 跳过
//      73a666: cmp  esi,ebp / je          ; 目标是自己 → 跳过
//      73a677: call [edx+0x1b8]           ; 目标格坐标 → edi
//      73a689: call [edx+0x1b8]           ; 自己格坐标 → eax
//      73a68f: mov  cx,[eax]              ; ┐
//      73a692: cmp  cx,[edi]              ; │ X 必须完全相等
//      73a695: jne  0x73a7d2              ; │ 不等就跳过 —— 这就是“只能同格上车”
//      73a69b: mov  dx,[eax+2]            ; │
//      73a69f: cmp  dx,[edi+2]            ; │ Y 必须完全相等
//      73a6a3: jne  0x73a7d2              ; ┘
//      73a6a9: call 0x65ad50(esi)         ; Contains(link)
//      73a6bd: [type+0x5e0] > 0           ; 载员容量
//      73a6d9: call [edx+0x278](0xf, esi) ; QueryCanEnter
//      73a768: mov  [ebp+0x11c],esi       ; 乘客.Transporter = 载具
//      73a740: call [edx+0x394]           ; 载具侧完成上车
//
//  所以“3 格上车”根本不需要自己装人：只要把 0x73A68F 开始的那 26 个字节
//  （两处 `cmp` + 两处 `jne`，到 0x73A6A9 的 push esi 为止）替换成
//  “距离 ≤ MaxCells 就当作同格”，后面的流程（Contains、容量、QueryCanEnter、
//  写 Transporter、载具侧收人）全部由原版继续跑，Ares 在该处的挂钩也照常触发。
//
//  这样：不写任何私有状态、不调 Add、不代劳引擎任何 call。
//  MaxCells=0 时行为与原版逐位一致。
//
//  .inj 同步改为： 73A68F=BoardingDistance_OnCellCompare,1A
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
static constexpr uintptr_t kCellCmpSite  = 0x0073A68F; // 覆盖起点（mov cx,[eax]）
static constexpr uintptr_t kCellCmpSame  = 0x0073A6A9; // 视作同格，继续原版流程
static constexpr uintptr_t kCellCmpSkip  = 0x0073A7D2; // 原版“跳过”的落点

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

    Log("init v13: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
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
// hook：0x73A68F 起 26 字节（两处格坐标 cmp + 两处 jne）
//   进入时 EAX = 乘客格坐标指针，EDI = 目标载具格坐标指针（都是栈上 CellStruct）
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

    if (g_cfg.Enabled && dx <= g_cfg.MaxCells && dy <= g_cfg.MaxCells) {
        if (g_lines < 300) {
            ++g_lines;
            Log("near: dx=%d dy=%d lim=%d -> 视作同格，交给原版流程", dx, dy, g_cfg.MaxCells);
        }
        return kCellCmpSame;
    }

    return kCellCmpSkip;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v13 dll attached");
    }
    return TRUE;
}
