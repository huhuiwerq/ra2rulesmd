// ===========================================================================
//  BoardingDistance.cpp  (v17)
//  —— v16 代码评审整改版（11 项，见本文件末尾“整改对照”）
//  ---------------------------------------------------------------------------
//  【原版流程（本机 gamemd 1.001 反汇编，全部地址与字节已核对）】
//
//      73a677  call [edx+0x1b8]        取目标格（GetMapCoords）
//      73a689  call [edx+0x1b8]        取自己格
//      73a68f  mov cx,[eax]            ┐
//      73a692  cmp cx,[edi]            │ X 格必须相等
//      73a695  jne 0x73A7D2            ┘
//      73a69b  mov dx,[eax+2]          ┐
//      73a69f  cmp dx,[edi+2]          │ Y 格必须相等
//      73a6a3  jne 0x73A7D2            ┘
//      73a6a9  push esi                ┐ Contains(链路)
//      73a6aa  mov ecx,ebp             │ this = ebp（乘客），arg = esi（载具）
//      73a6ac  call 0x65AD50           │ 遍历 [乘客+0xE4] / 长度 [+0xE8]
//      73a6b1  test al,al              │
//      73a6b3  je 0x73A7D2             ┘ 没有链路就跳过
//      73a6b9  mov eax,[esi]           ┐ GetType() → [type+0x5E0] 载员上限
//      73a6c3  mov ecx,[eax+0x5E0]     │
//      73a6c9  test ecx,ecx            │
//      73a6cb  jle 0x73A7D2            ┘ 上限 <= 0 → 跳过
//      73a6d9  call [edx+0x278]        ┐ CanEnter(0xF, 载具)
//      73a6df  cmp eax,1               │
//      73a6e2  jne 0x73A796            ┘ 非 1 → 去“设目的地、继续走”
//      73a6e8  push 0x0                ← 允许进入的第一条指令（jne 的 fallthrough）
//      73a796  push 1 / push 0 / call [eax+0x480]   SetDestination(0,1)
//      73a7ae  push 0 / push 5 / call [edx+0x1e8]   SetMission(5)
//
//  【本插件改什么】
//    只把“X/Y 格必须完全相等 + Contains 必须成立”换成“格距 <= MaxCells”。
//    容量上限与满载仍由我们自己判定（因为要跳过 CanEnter），落点严格对齐原版语义：
//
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
//  【ForceEnter=1 的副作用（务必知晓）】
//    1..MaxCells 时我们跳过 CanEnter(0xF, 载具) 这次调用，因此这几类规则不再由
//    引擎裁决：载具类型是否允许装载该兵种、Ares 在 CanEnter 上追加的自定义条件、
//    以及其它 CanEnter 内部检查。保留的有效约束只有：格距、载具存在性、载员上限
//    与当前载人数。若发现“不该上的车也能上”，把 ForceEnter 设为 0 即回到只放宽
//    格距、不做强制放行的模式。
//
//  【整改对照（对应评审 1P0 ~ 11P2）】
//    1P0  满载落点改为 kCanEnterFail = 0x73A796（原版 CanEnter 非 1 的去处），
//         不再是 0x73A7D2（那是“放弃”语义）
//    2P1  maxPass <= 0 与满载拆成两个分支，分别返 kCellCmpSkip / kCanEnterFail
//    3P1  type 指针读取改为显式 Readable + 解引用，不再用三元表达式短路
//    4P1  同格分支确实要真调 Contains —— 反汇编 0x73A6A9–0x73A6B3 已证实原版
//         在格相等之后必调 0x65AD50，故保留（MaxCells=0 时与原版等价）
//    5P1  0x73A6E8 已确认是“允许进入”的第一条指令（0x6A 00 = push 0x0，
//         紧接 0x73A6E2 jne 的 fallthrough）
//    6P2  Contains 调用方向已在正文与代码注释写明：this = EBP（乘客），arg = ESI
//    7P2  日志改为时间窗 + 总量双限（LogPerSec 每秒条数，MaxLogLines 总量，0=不限）
//    8P2  ForceEnter 副作用已写入本头注释与 ini 模板
//    9P2  头注释补全“情况 → 落点”映射表
//    10P2 Readable 改为跨 region 循环 VirtualQuery，逐段确认可读
//    11P2 已核对 0x73A6C9 test / 0x73A6CB jle 0x73A7D2，即容量上限 <= 0 时跳过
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
static constexpr uintptr_t kCellCmpSite  = 0x0073A68F; // hook 覆盖起点（mov cx,[eax]）
static constexpr uintptr_t kCellCmpCont  = 0x0073A6B9; // 原版格比较通过后的下一条（容量检查）
static constexpr uintptr_t kEnterPath    = 0x0073A6E8; // “允许进入”第一条（jne fallthrough）
static constexpr uintptr_t kCanEnterFail = 0x0073A796; // CanEnter 非 1 的去处（设目的地继续走）
static constexpr uintptr_t kCellCmpSkip  = 0x0073A7D2; // 原版两处 jne / je 的共同落点（跳过）

static constexpr uintptr_t kContainsFn   = 0x0065AD50; // bool __thiscall(FootClass* this, void* pTarget)

// ---------------------------------------------------------------------------
// 偏移
// ---------------------------------------------------------------------------
static constexpr int kLocationOff   = 0x9C;  // 3 x int32 lepton，1 格 = 256
static constexpr int kLeptonPerCell = 256;
static constexpr int kTypePtrOff    = 0x218; // TechnoTypeClass*
static constexpr int kMaxPassOff    = 0x5E0; // TechnoTypeClass::Passengers（载员上限）
static constexpr int kPassCountOff  = 0x114; // PassengerList 计数
static constexpr int kLinkCountOff  = 0xE8;  // [FootClass+0xE8] = 链路数组长度

// ---------------------------------------------------------------------------
struct Config {
    bool Enabled     = true;
    bool ForceEnter  = true;
    int  MaxCells    = 2;
    int  Verbose     = 1;
    int  LogPerSec   = 20;  // 每秒最多写多少条（0 = 不限，靠 MaxLogLines 兜底）
    int  MaxLogLines = 0;   // 单局总量上限（0 = 不限）
    char IniPath[MAX_PATH] = {};
};
static Config g_cfg;
static bool   g_inited = false;

// 日志限流：时间窗 + 总量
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

    Log("init v17: Enabled=%d ForceEnter=%d MaxCells=%d LogPerSec=%d MaxLogLines=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.ForceEnter, g_cfg.MaxCells,
        g_cfg.LogPerSec, g_cfg.MaxLogLines, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 跨 region 的可读性检查：逐段 VirtualQuery，直到覆盖完整区间
// ---------------------------------------------------------------------------
static bool Readable(const void* p, size_t bytes) {
    if (!p || bytes == 0) return false;
    uintptr_t cur = reinterpret_cast<uintptr_t>(p);
    const uintptr_t end = cur + bytes;
    if (end < cur) return false; // 溢出的极端情况

    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & PAGE_NOACCESS) return false;
        if (mbi.Protect & PAGE_GUARD) return false;
        const uintptr_t regionEnd =
            reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) return false; // 防止死循环
        cur = regionEnd;
    }
    return true;
}

// ---------------------------------------------------------------------------
// hook：0x73A68F 起 42 字节
//   进入时 EAX = 乘客格坐标指针，EDI = 目标载具格坐标指针，
//   EBP = 乘客对象（FootClass*），ESI = 目标载具对象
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
        // 原版依据：0x73A6A9 push esi / 0x73A6AA mov ecx,ebp / 0x73A6AC call 0x65AD50
        // 即 Contains(this = EBP 乘客, arg = ESI 载具)，其结果为假则 0x73A6B3 je 0x73A7D2。
        // 这段落在我们的覆盖区内，所以由这里原样重做一次，MaxCells=0 时行为与原版一致。
        if (!Readable(reinterpret_cast<void*>(passenger), kLinkCountOff + 4)
         || !Readable(reinterpret_cast<void*>(target), 4))
            return kCellCmpSkip;

        const bool has = reinterpret_cast<char(__thiscall*)(void*, void*)>(kContainsFn)(
            reinterpret_cast<void*>(passenger), reinterpret_cast<void*>(target)) != 0;

        Log("same: dx=0 dy=0 link=%d -> %s", (int)has, has ? "继续" : "原版跳过");
        return has ? kCellCmpCont : kCellCmpSkip;
    }

    if (!g_cfg.ForceEnter) {
        Log("near: dx=%d dy=%d lim=%d (ForceEnter=0，不强制)", dx, dy, g_cfg.MaxCells);
        return kCellCmpCont;
    }

    // ---- 放宽路径：跳过“载员上限检查 + CanEnter”，容量自己把关 ----
    if (!Readable(reinterpret_cast<void*>(target), kPassCountOff + 4))
        return kCellCmpSkip;

    const uintptr_t typePtrSlot = target + kTypePtrOff;
    if (!Readable(reinterpret_cast<void*>(typePtrSlot), 4))
        return kCellCmpSkip;
    const uintptr_t typePtr = *reinterpret_cast<uintptr_t*>(typePtrSlot);
    if (!Readable(reinterpret_cast<void*>(typePtr), kMaxPassOff + 4))
        return kCellCmpSkip;

    const int maxPass = *reinterpret_cast<int*>(typePtr + kMaxPassOff);
    const int curPass = *reinterpret_cast<int*>(target + kPassCountOff);

    if (maxPass <= 0) {
        // 原版 0x73A6C9 test / 0x73A6CB jle 0x73A7D2：这种载具本来就不收人
        Log("deny: dx=%d dy=%d 载员上限 %d <= 0 -> 原版跳过", dx, dy, maxPass);
        return kCellCmpSkip;
    }

    if (curPass >= maxPass) {
        // 原版没有显式满载判断，满载会让 CanEnter 返非 1 → 0x73A6E2 jne 0x73A796
        // （设目的地、继续走，而不是放弃）
        Log("deny: dx=%d dy=%d 容量 %d/%d 已满 -> 继续走（原版语义）", dx, dy, curPass, maxPass);
        return kCanEnterFail;
    }

    Log("force: dx=%d dy=%d lim=%d 容量 %d/%d -> 直接进入", dx, dy, g_cfg.MaxCells, curPass, maxPass);
    return kEnterPath;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v17 dll attached");
    }
    return TRUE;
}
