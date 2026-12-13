// AutoCrateHook.cpp  v0.9.54  —  红警2 自动捡宝箱 · Syringe 注入版
// ============================================================
//  ★ 版本标记：v0.9.54（按用户要求，注释只保留最近 3 次更新）
//     识别是不是这一版：第 1 行以 “// AutoCrateHook.cpp  v0.9.54” 开头，
//     且日志里会出现「units: items=0x… ← 单位列表」这种读取行。
//  硬规则：新增全局变量或函数，必须核对「定义行 < 首次使用行」，否则 C2065 / C3861。
//        局部变量同理：声明必须在同一块的使用之前（v0.9.37 曾因此漏声明 b）。
//
//  v0.9.54 移除外部接口，回到「DLL 自读」——按用户要求
//     用户明确：去掉需要 CE 的代码，地址与偏移他自己去 CE 里验证。本版删除：
//       [shared] 整段（enable / serial / tank_addr / crate_base / tank_cell_x/y / crates /
//       crate_stride / crate_cell_off / xy_shift）、PollSharedConfig()、ParseCellList()、
//       ReadCrates 的外部坐标分支、ReadTankPos 的 sharedCell 分支。
//     留下的自读路径（全部可用 ini 覆盖，代码里不再有外部写入入口）：
//       箱表    模块基址 + 0x47F940；stride 0x10；坐标在 +0x0C（X=>>8、Y=>>24）；FFFFFFFF 结尾
//       选中槽  0x122CF280（读不到时回退 0x0087F900）
//       单位表  0x008B3DC4（Items 指针），Count 在 +4
//       单位    HP +0x6C / Cell +0x558（高16=X 低16=Y）/ PixelX +0xA0 / PixelY +0x9C / Mission +0xAC
//     哪一项与实机不符，改 ini 对应键即可（[map] / [tank] / [trigger] / [units]），不必改代码。
//
//  v0.9.53 按实测偏移整合「选中 / 警戒 / 坐标」读取（TechReader.cpp）
//     用户给出 YR 1.001 实测的一组偏移，本版全部接入，并修正两处老错：
//       ① 格坐标：单位 +0x558 打包 u32，高 16 位 = X、低 16 位 = Y —— 直接是格，不用换算。
//          旧代码读的 +0x9C/+0xA0 其实是 PixelY/PixelX，而且 X/Y 顺序写反了。
//          ReadTankPos 新顺序：+0x558 打包格 → lepton（+0xA0 X / +0x9C Y）。
//       ② 警戒：Mission 在 +0xAC（Guard=5、Hunt=11），[trigger] mission_off 默认改 0xAC，
//          不用再按 G 前后 dump 标定了。
//       ③ 选中：0x122CF280 是「当前选中单位」指针槽（原 0x0087F900 留作回退）；
//          ActiveTankAddr 在无 hook、没填 tank.addr 时直接用它，选中坦克就能驱动。
//       ④ 单位列表：0x008B3DC4 = Items 指针、+4 = Count；[units] dump=1 时每 30 秒
//          打一次 HP / Cell / Mission / SEL，一眼看出那辆车在哪、是不是被选中。
//
//
//  v0.9.52 / v0.9.51 的 [shared] 外部接口已在 v0.9.54 整段移除（外部读内存 + ini 桥接下线）。
//
// ------------------------------------------------------------
//  历史更新已按用户要求移除（旧版说明见各版本交付包）。
//
//  实机已知（2026-12-08/09 日志 + CE）：
//     箱表基址 0x0087F940；坐标字段 +0x4C(X)/+0x4E(Y)，各 WORD
//     实测 3 个箱子 → 该字段只有 3 条真坐标，其余为 0x000FFF 类哨兵
//     主菜单保留上一局的值；进图加载时箱表清零；进图后箱子重新生成
//     箱子对象字段 X@+0x24（Y@+0x26）；断点样本 ESI=0x1C36DEB0 → 格(93,137)
//     坐标换算「格×256+128」已由 0x004824FD~0x0048250D 印证
//     .inj 的 4D9427 处为 00 B6 69 01 00（非原版 call），保持注释
#ifndef AUTOCRATE_USE_THREAD
#  define AUTOCRATE_USE_THREAD 1
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX          // 必须在 windows.h 之前：否则 min/max 宏会破坏 std::min/std::max

#include <windows.h>
#include <tlhelp32.h>     // v0.9.50：进程/模块快照 —— 用来核对「注入的到底是不是 CE 附加的那个进程」

#include <process.h>      // v0.3.18：_beginthreadex（由 CRT 自己初始化线程数据）

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// ============================================================
// Syringe 头：有官方头就用官方头，没有就内联等价定义
//
// 参考实现的第一行就是 #include <Syringe.h> —— 那个头来自 Syringe 发行包 /
// Ares 源码，本来就不用自己写。本机没有它，所以在这里内联等价物，
// 整个工程就只剩一个 .cpp：
//   REGISTERS    hook 回调收到的寄存器快照
//   EXPORT_FUNC  生成回调声明，并用 __pragma 把它按「无修饰名」导出
// ============================================================

#if defined(AUTOCRATE_USE_OFFICIAL_SYRINGE_H)

#  include <Syringe.h>

#else

struct REGISTERS {
    std::uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, eip;

    std::uint32_t EAX() const { return eax; }
    void EAX(std::uint32_t v) { eax = v; }
    std::uint32_t ECX() const { return ecx; }
    void ECX(std::uint32_t v) { ecx = v; }
    std::uint32_t EDX() const { return edx; }
    void EDX(std::uint32_t v) { edx = v; }
    std::uint32_t EBX() const { return ebx; }
    void EBX(std::uint32_t v) { ebx = v; }
    std::uint32_t ESP() const { return esp; }
    void ESP(std::uint32_t v) { esp = v; }
    std::uint32_t EBP() const { return ebp; }
    void EBP(std::uint32_t v) { ebp = v; }
    std::uint32_t ESI() const { return esi; }
    void ESI(std::uint32_t v) { esi = v; }
    std::uint32_t EDI() const { return edi; }
    void EDI(std::uint32_t v) { edi = v; }
    std::uint32_t EIP() const { return eip; }
    void EIP(std::uint32_t v) { eip = v; }
};

// 回调声明：extern "C" __declspec(dllexport) DWORD __stdcall name(REGISTERS* R)
//
// 关键是前面那句 __pragma：
//   __stdcall 在 32 位下会把导出名修饰成 _name@4，而 .inj 里写的是不带修饰的
//   name，加载器用 GetProcAddress(name) 精确查找，对不上就装不上 hook。
//   /EXPORT:name=_name@4 让导出表里多出一条无修饰名，两条并存互不冲突。
//   这样就不用再单独维护一个 .def 文件。
#if !defined(EXPORT_FUNC)
#  define EXPORT_FUNC(name)                                                   \
      __pragma(comment(linker, "/EXPORT:" #name "=_" #name "@4"))             \
      extern "C" __declspec(dllexport) DWORD __stdcall name(REGISTERS* R)
#endif

#endif  // AUTOCRATE_USE_OFFICIAL_SYRINGE_H

// ============================================================
// 全局状态（全部在游戏主线程里被访问，不做跨线程同步）
// ============================================================

static HINSTANCE g_hinst = nullptr;
static char g_iniPath[MAX_PATH] = {0};
static char g_logPath[MAX_PATH] = {0};

static volatile LONG g_inited = 0;   // v0.9.17：配置状态 —— 0=未开始 1=正在加载 2=加载完成
static volatile LONG g_inHook = 0;   // 防重入
static volatile LONG g_stop = 0;     // F10 之后不再干活
static volatile LONG g_paused = 0;   // F9 暂停/继续
static DWORD g_lastStep = 0;         // 上次逻辑步进的时间戳
static volatile LONG g_kick = 0;     // 心跳计数器（BeatOnce 走 InterlockedExchange，必须是 LONG）
static HANDLE g_thread = nullptr;    // 工作线程句柄（v0.3.14：不依赖 hook 也能跑）
static volatile LONG g_worker_started = 0;  // v0.3.19：单实例保护，只允许建一个工作线程
// v0.6.3：最近一次步进是谁驱动的。0 = hook 回调，1 = 工作线程，-1 = 还没跑过。
// 心跳行会把它打出来 —— 这样「hook 到底有没有装上」不用再靠猜 hb: 有没有出现。
static volatile LONG g_lastDriver = -1;
// v0.9.3：hook 被真正调用过多少次。装上了但一直是 0，就说明这个 call 根本没被走过。
static volatile LONG g_hookHits = 0;

// v0.5.0：警戒触发状态。hook 回调每次都会带单位对象（ESI），
// 命中警戒任务就记下来，Tick 只在这个状态为真时干活。
static volatile LONG g_guardActive = 0;    // 1 = 已检测到警戒，允许捡箱
static volatile LONG g_guardUnit = 0;      // 触发警戒的单位对象地址（32 位进程，LONG 装得下）
// v0.9.8：回调只写这两个，逻辑交给线程
static volatile LONG g_hookUnit = 0;        // hook 最近见过的单位地址
static volatile LONG g_syringeHits = 0;     // AutoCrate_Tick 被调用次数
static volatile LONG g_hookSeen = 0;        // v0.9.10：回调交出单位的次数（线程侧采样用）
// v0.9.43：是否已进入对局。1 = 用户按热键手动标记过（再按一次取消）。
// 这是最可靠的判据 —— 加壳后 ScenarioClass / GameMode 那套社区偏移全失效，
// 纯内存自动判断只能靠「坦克位置可读」或「hook 见过单位」这两个间接信号。
static volatile LONG g_ingameManual = 0;

// 当前要操作的坦克地址：优先用 hook 给的警戒单位，其次才用 ini 里手填的。
// v0.6.2：这里只留声明 —— 实现要读 g_cfg，而 g_cfg 定义在后面（Cfg 结构之后）。
static std::uint32_t ActiveTankAddr();

// v0.6.0：地图宽高改为可配（原来写死 128，地图比 128 宽时会串格）。
// 只要 g_mapW >= 实际地图宽度，cell = y*g_mapW + x 就是唯一编码；宁大不宁小。
static int g_mapW = 512;
static int g_mapH = 512;
static const int kLepton = 256;      // 每格 256 lepton

// hook 落点：ini 里可改，默认对应 AutoCrateHook.dll.inj 那一行
static std::uint32_t g_resumeAddr = 0x004D942C;  // 回调结束后跳回的地址
static std::uint32_t g_vanillaCall = 0x0070D8F0; // 被覆盖掉的 call，回调里原样补调
// v0.9.4：g_hookTarget 提前到这里 —— StepIfDue 的心跳（hookstat 行）在 1722 就要读它，
// 而它原来定义在 1819，MSVC 直接报 C2065: 'g_hookTarget': undeclared identifier。
// 加壳版搜出真实地址后，AdaptToRelocatedExe 会把它改成搜索命中的那个地址。
static std::uint32_t g_hookTarget = 0x004D9427;
// v0.9.2：1 = 地址已按真实基址平移（加壳版）。放在这里是因为 EnsureInit 也要读它，
// 而 EnsureInit 在本文件靠前的位置 —— 定义必须早于任何使用，否则又是 C2065。
static volatile LONG g_hookAdapted = 0;

using Pos = std::pair<int, int>;

inline int XyCell(int x, int y) { return y * g_mapW + x; }
inline Pos CellXy(int cell) { return Pos(cell % g_mapW, cell / g_mapW); }
inline int LeptonToCell(std::uint32_t v) { return (int)(v / (std::uint32_t)kLepton); }
inline bool ValidXy(Pos p) {
    return p.first >= 0 && p.first < g_mapW && p.second >= 0 && p.second < g_mapH;
}

// ============================================================
// 日志：只用 Win32 文件接口，不碰 CRT 的文件流
//
// 参考实现就是这么做的（CreateFileA + WriteFile + 每次开关句柄）：
// 加载器锁、dllmain 阶段都安全，也不需要在 DLL 里持有 FILE* 全局对象。
// ============================================================

// v0.7.2：前置声明 —— ThreadBodyImpl（约 1490 行）里要调 LogHookState，
// 而它的定义在 DllMain 之前（约 1533 行）。不先声明就是
// C3861: 'LogHookState': identifier not found（v0.7.1 的编译错误）。
static void LogHookState(const char* when);

static void RawLog(const char* text) {
    OutputDebugStringA("[AutoCrateHook] ");
    OutputDebugStringA(text);
    OutputDebugStringA("\n");

    if (!g_logPath[0]) return;
    HANDLE h = CreateFileA(g_logPath, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    // v0.9.13：文件刚创建（长度 0）时先写 UTF-8 BOM。
    // 日志内容一直是 UTF-8（源码 /utf-8 + WriteFile 原样字节），但缺 BOM 时
    // 记事本会按 ANSI(GBK) 解码 → 中文全乱。加上 BOM 后任何编辑器都能正确识别。
    {
        LARGE_INTEGER fsz;
        fsz.QuadPart = 0;
        if (GetFileSizeEx(h, &fsz) && fsz.QuadPart == 0) {
            DWORD w0 = 0;
            const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
            WriteFile(h, bom, 3, &w0, nullptr);
        }
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[1024];
    int n = std::snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s\r\n",
                          st.wHour, st.wMinute, st.wSecond, text);
    if (n > 0) {
        DWORD written = 0;
        WriteFile(h, line, (DWORD)n, &written, nullptr);
    }
    CloseHandle(h);
}

// v0.7.3：先查页状态，再读字节。
// 实测教训：ReadProcessMemory 对「未提交」的页会失败或给出全零，单看字节值会把
// 「这个地址根本无效」误判成「hook 被清零了」。带上 State/Protect 才能定性：
//   State=COMMIT + 读到 E8 C4 44 23 00 → 地址有效、hook 未装
//   State=RESERVE / FREE            → 地址无效（社区偏移对这份 exe 不适用）
//   State=COMMIT 但 Protect=NOACCESS → 有效但被保护
// v0.8.2：前置声明（保险）。
// 当前实现里 LogSelfExports 定义在 460 行、调用在 ThreadPrologue（1681 之后），
// 顺序本来是对的，不会报 C3861。但函数一旦被挪动就会重演 C3861/C2065（已犯三次），
// 所以对这类「先定义、后被更晚的函数调用」的自检函数统一加声明，成本为零。
static void LogSelfExports();

static void LogAddrState(const char* tag, std::uint32_t addr) {
    char buf[300];
    if (!addr) {
        std::snprintf(buf, sizeof(buf), "addr(%s): 未配置(0) —— 这一项目前不参与工作", tag);
        RawLog(buf);
        return;
    }
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery((LPCVOID)(std::uintptr_t)addr, &mbi, sizeof(mbi)) == 0) {
        std::snprintf(buf, sizeof(buf), "addr(%s): 0x%08X VirtualQuery 失败 err=%lu",
                      tag, addr, (unsigned long)GetLastError());
        RawLog(buf);
        return;
    }
    const char* st = (mbi.State == MEM_COMMIT) ? "COMMIT"
                    : (mbi.State == MEM_RESERVE) ? "RESERVE"
                    : (mbi.State == MEM_FREE) ? "FREE" : "?";
    // v0.9.50：连同 AllocationBase / Type / RegionSize 一起打 —— CE 页头显示的就是这几个字段，
    // 逐项对比就能判定「CE 看到的这块」和「本进程的这块」到底是不是同一块。
    std::snprintf(buf, sizeof(buf),
                  "addr(%s): 0x%08X State=%-7s Protect=0x%lX allocBase=0x%08X type=0x%lX region=0x%lX",
                  tag, addr, st, (unsigned long)mbi.Protect,
                  (unsigned)(std::uintptr_t)mbi.AllocationBase,
                  (unsigned long)mbi.Type, (unsigned long)mbi.RegionSize);
    RawLog(buf);

    if (mbi.State != MEM_COMMIT) return;   // 未提交就别读，读了也是零

    std::uint32_t w[4] = {0};
    SIZE_T got = 0;
    if (ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)addr, w, 16, &got) && got == 16) {
        std::snprintf(buf, sizeof(buf), "addr(%s): 前 16 字节 %08X %08X %08X %08X", tag, w[0], w[1], w[2], w[3]);
        RawLog(buf);
    } else {
        std::snprintf(buf, sizeof(buf), "addr(%s): 16 字节读取失败（保护或跨页）", tag);
        RawLog(buf);
    }
}

// v0.9.50：回答「为什么读不到 0x0087F940」—— 先把「我是哪个进程」摆出来。
// 判据：这里打出的 exe 路径若不是你正在玩的那个 gamemd.exe，就说明注入的对象错了。
static void DumpProcessIdentity() {
    char b[400];
    char path[260] = {0};
    GetModuleFileNameA(NULL, path, (DWORD)sizeof(path));
    std::snprintf(b, sizeof(b), "proc: pid=%lu path=%s",
                  (unsigned long)GetCurrentProcessId(), path);
    RawLog(b);
    HANDLE hs = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hs != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32 pe;
        pe.dwSize = sizeof(pe);
        const DWORD self = GetCurrentProcessId();
        for (BOOL ok = Process32First(hs, &pe); ok; ok = Process32Next(hs, &pe)) {
            if (pe.th32ProcessID == self) {
                std::snprintf(b, sizeof(b), "proc: 父进程 pid=%lu",
                              (unsigned long)pe.th32ParentProcessID);
                RawLog(b);
                break;
            }
        }
        CloseHandle(hs);
    }
}

// v0.9.50：模块表只打 base/size（不碰 TCHAR，避免字符集差异）。
// 若这里没有 base=0x00400000 且 size>=0x100000 的项，就说明完整的原版映像不在本进程。
static void DumpModules() {
    char b[300];
    HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (h == INVALID_HANDLE_VALUE) { RawLog("mod: 创建快照失败"); return; }
    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    int n = 0;
    std::uint32_t bigBase = 0, bigSize = 0;
    for (BOOL ok = Module32First(h, &me); ok; ok = Module32Next(h, &me)) {
        ++n;
        const std::uint32_t mb = (std::uint32_t)(std::uintptr_t)me.modBaseAddr;
        const std::uint32_t ms = (std::uint32_t)me.modBaseSize;
        if (ms > bigSize) { bigSize = ms; bigBase = mb; }
        if (n <= 64) {
            std::snprintf(b, sizeof(b), "mod[%d]: base=0x%08X size=0x%X", n, mb, ms);
            RawLog(b);
        }
    }
    CloseHandle(h);
    std::snprintf(b, sizeof(b),
                  "mod: 共 %d 个；最大 size=0x%X @0x%08X（没有 base=0x00400000 且 size>=0x100000 的项，"
                  "就说明真正的游戏在别的进程里）", n, (unsigned)bigSize, (unsigned)bigBase);
    RawLog(b);
}

// v0.8.1：把自身 PE 导出表写进日志。
// 目的：用户不用装 Visual Studio、不用跑 dumpbin /exports，也能确认
// .inj 里那个名字到底在不在导出表里 —— 这是 hook 装不上的另一个高频原因。
// 判读：
//   含 AutoCrate_Tick       → .inj 用无修饰名（当前写法）
//   只有 _AutoCrate_Tick@4  → .inj 要改成 _AutoCrate_Tick@4,5（stdcall 修饰名）
static void LogSelfExports() {
    __try {
        const std::uintptr_t base = (std::uintptr_t)g_hinst;
        if (!base) { RawLog("exports: g_hinst 为空，跳过"); return; }
        const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) { RawLog("exports: 自身 DOS 头异常"); return; }
        const IMAGE_NT_HEADERS32* nt =
            (const IMAGE_NT_HEADERS32*)(base + (std::uintptr_t)dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) { RawLog("exports: 自身 NT 头异常"); return; }
        const IMAGE_DATA_DIRECTORY dir =
            nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!dir.VirtualAddress || !dir.Size) {
            RawLog("exports: 本 DLL 没有导出表 —— .inj 里的名字永远找不到，hook 必然装不上");
            return;
        }
        const IMAGE_EXPORT_DIRECTORY* ex = (const IMAGE_EXPORT_DIRECTORY*)(base + dir.VirtualAddress);
        const DWORD* nameRvas = (const DWORD*)(base + ex->AddressOfNames);
        bool plain = false;
        bool mangled = false;
        char buf[300];
        int off = std::snprintf(buf, sizeof(buf), "exports: 共 %u 个导出名:",
                                (unsigned)ex->NumberOfNames);
        for (DWORD i = 0; i < ex->NumberOfNames; ++i) {
            const char* nm = (const char*)(base + nameRvas[i]);
            if (std::strcmp(nm, "AutoCrate_Tick") == 0) plain = true;
            if (std::strcmp(nm, "_AutoCrate_Tick@4") == 0) mangled = true;
            if (i < 6 && off < (int)sizeof(buf) - 40)
                off += std::snprintf(buf + off, sizeof(buf) - (size_t)off, " %s", nm);
        }
        RawLog(buf);
        std::snprintf(buf, sizeof(buf),
                      "exports: AutoCrate_Tick=%s  _AutoCrate_Tick@4=%s  → .inj 应写 %s",
                      plain ? "有" : "无", mangled ? "有" : "无",
                      plain ? "4D9427=AutoCrate_Tick,5" : "4D9427=_AutoCrate_Tick@4,5");
        RawLog(buf);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        RawLog("exports: 解析自身导出表时出现异常（已吞掉，不影响游戏）");
    }
}

// v0.8.4：地址重定位（rebase）。
//
// v0.8.2 实机日志给了三个同时出现的症状：
//   addr(thread-start): 0x004D9427 State=COMMIT Protect=0x4    ← 代码页却是 READWRITE
//   addr(thread-start): 前 16 字节 00000000 00000000 ...        ← 全零
//   addr(map_obj) / addr(select) / addr(crate+0x15C/0x158/0x170) 全部 State=RESERVE
// 前两个说明该 VA 处不是 gamemd.exe 的 .text（静态分析确认那里应是 E8 C4 44 23 00），
// 后一组说明三个社区偏移也同样落在一块未提交的内存上。
// 四个绝对 VA 一起失效、且失效方式一致 —— 同一个根因：exe 没加载在 0x400000。
//
// 所以这里不只诊断，直接把 delta = 真实基址 - 0x400000 记下来，供 Reb() 统一换算。
// delta 为 0（exe 确实在 0x400000）时 Reb() 原样返回，行为与之前完全一致，零回归。
static volatile LONG g_addrDelta = 0;   // 真实 base - 0x400000（有符号）
static volatile LONG g_deltaReady = 0;  // 1 = 已算过

// 把「exe 内的静态 VA」换算到本次运行的真实地址。
// 注意：只用于 exe 映像内的全局槽（map_obj / select_addr / crate 槽）。
// 堆上对象地址（如 CE 标定出来的 [tank] addr）是运行时地址，不能加 delta。
static std::uint32_t Reb(std::uint32_t a) {
    if (!a) return 0;
    return (std::uint32_t)((std::intptr_t)a + (std::intptr_t)g_addrDelta);
}

// v0.8.3：确认 gamemd.exe 的真实加载基址，并给出 .inj 应该写的地址。
//
// 决定性证据（v0.8.2 实机日志）：
//   addr(thread-start): 0x004D9427 State=COMMIT Protect=0x4   ← PAGE_READWRITE
//   addr(thread-start): 前 16 字节 00000000 00000000 ...       ← 全零
// 代码页不可能是可读写、更不可能全零。静态分析已确认 0x4D9427 是
// `E8 C4 44 23 00`（call 0x70D8F0），所以唯一解释是：该 VA 处不是 gamemd.exe 的
// .text —— exe 没加载在 0x400000（被 ASLR 重定位）。而 Syringe 按 exe 头里的
// ImageBase(0x400000) 计算 hook 地址，于是整体错位，.inj 装到了别处或写坏。
//
// 这里把主模块基址读出来，并按 RVA 换算真实地址，两种位置各读一次：
//   旧地址有原版字节  → 地址没错，问题在别处
//   真实地址有原版字节 → 结论：把 .inj 那一行改成 base+RVA
// v0.8.4：顺带把 delta 写入 g_addrDelta（若 EnsureRebase 尚未算过），
//         并把 map_obj 换算后的地址一起打出来 —— 一次实机就能同时验证 hook 与箱位。
// v0.9.42：按用户要求，基址一律通过模块名取，不写死绝对地址。
// 先 GetModuleHandleA("gamemd.exe")；取不到才回退主模块（Syringe 注入下通常就是 exe 本身）。
static std::uint32_t ModuleBaseByName(const char* name) {
    HMODULE h = name ? GetModuleHandleA(name) : nullptr;
    if (!h) h = GetModuleHandleA(nullptr);
    return (std::uint32_t)(std::uintptr_t)h;
}

// v0.9.42：PE 头里的 ImageBase 也运行时读，不再硬编码 0x00400000。
static std::uint32_t ReadPeImageBase(HMODULE hmod) {
    if (!hmod) return 0;
    __try {
        const unsigned char* p = (const unsigned char*)hmod;
        const std::uint32_t lfanew = *(const std::uint32_t*)(p + 0x3C);
        const unsigned char* nt = p + lfanew;
        return *(const std::uint32_t*)(nt + 24 + 28);   // OptionalHeader.ImageBase
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void LogMainModuleBase() {
    __try {
        // v0.9.42：基址按模块名取；ImageBase 从 PE 头读，两者都不写死。
        const HMODULE hByName = GetModuleHandleA("gamemd.exe");
        const HMODULE hMain = GetModuleHandleA(nullptr);
        const std::uintptr_t base = (std::uintptr_t)(hByName ? hByName : hMain);
        const std::uintptr_t kVa = 0x004D9427;          // .inj 里写的地址
        const std::uint32_t peIb = ReadPeImageBase(hMain);
        const std::uintptr_t kImageBase = peIb ? (std::uintptr_t)peIb : 0x00400000u;
        const std::uintptr_t rva = kVa - kImageBase;    // 0x000D9427
        const std::uintptr_t realVa = base + rva;

        if (!g_deltaReady) {
            g_addrDelta = (LONG)((std::intptr_t)base - (std::intptr_t)kImageBase);
            InterlockedExchange(&g_deltaReady, 1);
        }

        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "mainmod: base=0x%08X（byName(\"gamemd.exe\")=0x%08X 主模块=0x%08X PE头ImageBase=0x%08X %s）",
                      (unsigned)base, (unsigned)(std::uintptr_t)hByName,
                      (unsigned)(std::uintptr_t)hMain, (unsigned)kImageBase,
                      base == kImageBase ? "一致" : "不一致 → 已被重定位");
        RawLog(buf);

        std::uint32_t w1 = 0, w2 = 0;
        SIZE_T g1 = 0, g2 = 0;
        const bool ok1 = ReadProcessMemory(GetCurrentProcess(), (LPCVOID)kVa, &w1, 4, &g1) && g1 == 4;
        const bool ok2 = ReadProcessMemory(GetCurrentProcess(), (LPCVOID)realVa, &w2, 4, &g2) && g2 == 4;
        std::snprintf(buf, sizeof(buf),
                      "mainmod: 0x%08X(.inj 地址)=%s %08X | 0x%08X(base+RVA 0x%X)=%s %08X"
                      "（原版应为 E8 C4 44 23 00）",
                      (unsigned)kVa, ok1 ? "ok" : "读失败", ok1 ? w1 : 0u,
                      (unsigned)realVa, (unsigned)rva,
                      ok2 ? "ok" : "读失败", ok2 ? w2 : 0u);
        RawLog(buf);

        if (base != kImageBase) {
            if (ok2 && w2 == 0x2344C4E8u) {
                std::snprintf(buf, sizeof(buf),
                              "mainmod: 结论 —— 真实代码在 base+RVA。请把 .inj 那一行改成："
                              "%X=AutoCrate_Tick,5",
                              (unsigned)realVa);
            } else if (ok1 && w1 == 0x2344C4E8u) {
                std::snprintf(buf, sizeof(buf),
                              "mainmod: 结论 —— 旧地址 0x%08X 处有原版字节，地址没错；"
                              "hook 装不上另有原因（看 syringe.log 的 Done 数字）",
                              (unsigned)kVa);
            } else {
                std::snprintf(buf, sizeof(buf),
                              "mainmod: 两个位置都不是原版字节 —— exe 可能不是静态分析那份，"
                              "需要重新对 gamemd.exe 反汇编定位这个 call");
            }
            RawLog(buf);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        RawLog("mainmod: 读主模块信息时异常（已吞掉，不影响游戏）");
    }
}

static void Log(const char* fmt, ...) {
    char buf[900];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    RawLog(buf);
}

// 只写一次的「首次调用」心跳：看到它就证明该 hook 真的装上并被调用了
static void BeatOnce(volatile LONG* flag, const char* fmt, ...) {
    if (InterlockedExchange(flag, 1) != 0) return;
    char buf[400];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    RawLog(buf);
}

// ============================================================
// 进程内内存访问：SEH 包住，读不到就返回 false，绝不炸游戏
//
// 注意：MSVC 下含 C++ 对象的函数不能带 __try（C2712），所以这两个小函数
// 只做纯指针操作，调用方随便用。
// ============================================================

static bool SafeRead32(std::uint32_t addr, std::uint32_t* out) {
    if (!addr) return false;
    __try {
        *out = *(volatile std::uint32_t*)(std::uintptr_t)addr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// v0.6.0：写内存字段的实现整段删除 —— 下发只走 MoveTo 虚函数，
// 留着没有调用者的 static 函数只会让编译器报 C4505。

// ============================================================
// 配置：GetPrivateProfileStringA / IntA 读 AutoCrateHook.ini（唯一生效的配置文件）
// ============================================================

enum Metric { kCheb = 0, kManhattan = 1, kEuclid = 2 };

struct Cfg {
    // v0.9.34：链表时代那一组字段（base / next_off / cell_off / cell_mode /
    // node_size / max_nodes）已全部删除 —— 箱子不是链表，是连续数组：
    //   基址 = 模块基址 + 0x47F940（[map] calibrate_base 可覆盖）
    //   每组 0x10 字节，组内 +0x0C=X、+0x0E=Y（各 1 字节），以 FFFFFFFF 结尾
    // 留着它们只会让人误以为还在走链表，而且 cell_off=0x10 这类旧值极易被误用。

    // [diag] 标定辅助（v0.3.20）：候选指针槽列表，心跳时逐槽打印原始 DWORD
    std::vector<std::uint32_t> diagSlots;

    // [tank] 坦克
    std::uint32_t tankAddr = 0;
    // v0.9.54：原来这里有一整套 [shared] 外部接口（serial 热重载 / crates 坐标列表），
    // 按用户要求整段移除 —— 现在是纯自读：地址与偏移全部由下面的字段 + ini 决定。
    // v0.9.53：按用户提供的 TechReader.cpp（YR 1.001 实测）校正 ——
    //   +0xA0 = PixelX、+0x9C = PixelY（lepton，1 格 = 256）；原来写的 0x9C/0xA0 正好反了。
    int offX = 0xA0;   // 单位 lepton 坐标 X
    int offY = 0x9C;   // 单位 lepton 坐标 Y
    int cellOff = 0x558;   // 打包格坐标 u32：高 16 位 = X、低 16 位 = Y（0 = 不用这组）
    int hpOff = 0x6C;      // 血量：<=0 或过大视为死亡/垃圾对象
    // v0.9.53：单位列表（TechReader 实测 0x008B3DC4 = Items 指针、+4 = Count）
    std::uint32_t footArray = 0x008B3DC4;
    int footCountOff = 4;
    int unitListMax = 80;
    bool dumpUnits = true;

    // [search]
    int radius = 8;
    Metric metric = kCheb;

    // [pick]
    int order = 0;
    double timeoutSec = 20.0;
    double reissueSec = 4.0;
    double blackTtlSec = 45.0;

    // [patrol]
    bool patrolEnable = true;
    int patrolSteps = 6;
    std::string patrolDir = "random";
    double patrolSpeed = 3.0;
    bool patrolAvoidBack = true;
    double patrolPauseSec = 1.0;

    // [exec]
    // v0.6.0：dest_off / mission_off 两条「写字段」路径已删除（P0-1）。
    //   原因：Destination 在对象里是 CoordStruct*，不是格索引；把 y*W+x 写进指针字段，
    //   引擎下一秒就把它当地址解引用 → 不动或直接 IE。
    //   现在唯一下发路径是 UnitClass::MoveTo 虚函数（vtable + moveto_vt_off）。
    int execVtOff = 0x4FC;             // vtable 中 MoveTo 的槽偏移（GrizzlyCrateBot 实测）
    bool write = false;                // 1 = 真的下达；先确认虚表偏移正确再开
    double intervalSec = 0.4;

    // [trigger] 警戒触发（v0.5.0，v0.6.0 加选中校验）
    int guardOff = 0xAC;               // v0.9.53：TechReader 实测 +0xAC = Mission（Guard=5 / Hunt=11），不再需要标定
    int guardValA = 5;                 // Mission = Guard
    int guardValB = 11;                // Mission = AreaGuard
    bool requireTank = false;          // 1 = 触发单位必须等于 [tank] addr
    // v0.6.0（P0-3）：Mission_Enter 对所有阵营都触发，敌方 AI 单位按警戒也会被接管。
    // 用「当前选中对象」做准入门槛：只有你自己框选的那辆才算，连 tank.addr 都不用填。
    std::uint32_t selectAddr = 0x122CF280;  // v0.9.53：TechReader 实测「当前选中单位」指针槽（旧值 0x0087F900 留作回退）
    bool requireSelected = true;            // 1 = 触发单位必须等于 select_addr 里的值
    // v0.7.0：0 = 不需要警戒，直接干活（调试用）。
    // 实机日志证实 .inj 未生效时 hook 一次都不调用，CheckGuard 永远不跑，
    // g_guardActive 一直是 0 —— 于是 Tick 首句就 return，什么都不做。
    // 想在无 hook 的情况下验证巡逻/捡箱链路，把这项设 0。
    bool requireGuard = true;

    // [map] 箱子槽位（v0.5.1，结构来自用户提供的 GrizzlyCrateBot 实测）
    std::uint32_t mapObj = 0x0087F7E8; // MapClass 对象本体（不是指针槽）
    int crateOff = 0x15C;              // 箱子数组偏移
    int crateStride = 0x10;            // 每个槽位跨度
    int crateCellOff = 0x0C;           // 槽内格坐标偏移（u32 低 16 位 x、高 16 位 y）
    int crateSlots = 0x100;            // 槽位个数
    int crateCount = 0;                // v0.9.27：已知宝箱数量（0=未知），标定时优先匹配该数量
    // v0.9.46：候选 dump。CE 实测数量字段是 15 而地图上只有 3 个箱子，说明指针数组里
    // 混着非箱子对象；把每项的指针、原始字段、解析坐标全打出来，由坐标自己分辨谁是真箱。
    int dumpCandidates = 1;            // 1=每 20 次读取 dump 一轮 cand[i]，0=不打
    // v0.9.47：与 table_layout 无关，节流把「模块基址 + 0x47F940」的原始字节落成 tbl-probe。
    // 用户 CE 图证明那块属于 gamemd.exe 映像（AllocationBase=0x00400000、读/写、长 0x23000），
    // 不是线程栈，所以脚本布局（stride 0x10 / +0x0C=X / +0x0E=Y）值得再验一次。
    int dumpTable = 1;                 // 1=每 20 拍打一次 tbl-probe，0=不打
    // v0.9.48：坐标在项首 4 字节（低字节 X、次低字节 Y）。万一这份 exe 的顺序是反的，
    // 把 xy_swap 置 1 即可对调，不必改代码重新编译。
    // v0.9.49：坐标取 +0x0C 起 4 字节里的第几对字节 —— 8=高字节对（默认，用户实证），
    // 0=低字节对（旧脚本的取法，那两位恒为 0，所以一直读不到）。
    int xyShift = 8;                   // 8 / 0，只允许这两个值
    int xySwap = 0;                    // 0=低字节是 X，1=低字节是 Y
    // v0.9.28：标定时机。实测「主菜单保留上一局的值 / 进图加载时箱表清零 / 进图后箱子才重新生成」，
    // 所以默认只等「清零 → 重新有值」这次跃迁之后再标定。
    // v0.9.31：标定/探针用的「箱表槽 0 坐标字段」绝对地址。0 = 用内置的 0x0087F940。
    // 加壳版里 0x0087F940 可能整块未提交（实机日志 v0.9.30：先是 RESERVE、后来读失败），
    // 而壳可能把原版 gamemd 解包到别的基址 —— 那时把这个值改成普查给出的候选地址即可。
    std::uint32_t calibrateBase = 0;
    // v0.9.48：默认回到 0=script —— 用户 CE 实证 0x87F940 处 stride 0x10、3 组、坐标在项首、
    // FFFFFFFF 收尾，与地图上 3 个箱子完全对上。2=array 保留可切。
    int tableLayout = 0;               // 0=script（默认），2=array（指针数组），1=legacy
    // v0.9.33：是否在全内存按「表尾 FFFFFFFF」反查箱表基址（1=跑一次，默认开）
    int findTable = 1;
    // v0.9.36：反查改成轮次制 —— 每 20 秒扫一轮并试读，直到采纳成功或超时。
    int findWaitSec = 600;
    // v0.9.43：是否已进入对局。0=auto（坦克位置/hook 回调）1=hotkey（手动标记）2=always
    int ingameMode = 0;
    std::uint32_t ingameHotkey = 0x78;   // F9
    int calibMode = 0;                 // 0=auto（等跃迁，每局一次）1=force（旧行为：按扫描拍标定）2=off
    int calibDelayMs = 1500;           // 跃迁后再等多久才读（给箱子生成留时间）
    int calibWaitSec = 900;            // 等跃迁的上限秒数，超时只提示、不自动标定
    int crateScanMs = 0;               // 0 = 每次都读；>0 = 按毫秒节流自动扫偏移
    std::vector<int> crateOffCands;    // v0.5.2：候选偏移列表（空 = 只用 crate_off 单值）
    // v0.9.5：(偏移, 步长, 格内偏移) 三元组候选，来自 ini 的 crate_combos。
    // 实机日志证明 stride 与 cell 一旦配错，读到的永远是 FFFFFFFF，会被当成「槽位全空」。
    std::vector<int> comboOff, comboStride, comboCell;
    // v0.6.0（建议 4）：地图实际宽高。cell = y*map_w + x，写死 128 会在大地图上串格。
    // 只要配置值 >= 实际宽高就不会串格，宁大不宁小；填错只会让编号变稀疏，不会读错格子。
    int mapW = 512;
    int mapH = 512;
    bool mapObjIsPtr = false;          // 1 = map_obj 是存放对象指针的槽（默认 0 = 对象本体）
    // v0.8.4：exe 被 ASLR 重定位时，exe 内所有静态 VA 都要加 delta = 真实 base - 0x400000。
    // 1 = 自动换算（默认）；0 = 用 ini 里的原值（想手工填绝对地址时用）。
    bool rebaseEnable = true;

    // v0.9.0：[selfhook] 自己做 inline hook，不再依赖 Syringe 的 .inj。
    // PE 核对已证明该 exe 无 ASLR（DllCharacteristics=0、无 .reloc），
    // 0x004D9427 静态字节就是 E8 C4 44 23 00 —— 地址没错，是写入内容被写成了 0。
    bool selfHookEnable = true;
    std::uint32_t selfHookTarget = 0x004D9427;  // 被覆盖的 5 字节 call 起始
    // v0.9.1：现场不是原版时，是否全内存搜索原版 call（应对加壳/重定位），默认开
    bool selfHookScanReloc = true;
    // v0.9.12：进对局后若箱子仍为 0，做一次全内存搜索并打印「箱子表候选」
    bool autoScan = true;

    // [hook]
    std::uint32_t resumeAddr = 0x004D942C;
    std::uint32_t vanillaCall = 0x0070D8F0;

    // [log]
    int logPerSec = 20;
    int maxLogLines = 0;
};

static int g_logWinCount = 0;
static int g_logTotal = 0;
static DWORD g_logWinStart = 0;

static std::string IniStr(const char* sec, const char* key, const char* def) {
    char buf[512] = {0};
    GetPrivateProfileStringA(sec, key, def, buf, sizeof(buf), g_iniPath);
    return std::string(buf);
}

// v0.5.2：解析 "0x15C" / "15C" / "348" 这类整数（兼容十六进制前缀），零库依赖
static int ParseIntAuto(const std::string& t) {
    if (t.empty()) return 0;
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
        int v = 0;
        for (size_t i = 2; i < t.size(); ++i) {
            const char ch = t[i];
            int d;
            if (ch >= '0' && ch <= '9') d = ch - '0';
            else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
            else break;
            v = v * 16 + d;
        }
        return v;
    }
    int v = 0;
    for (size_t i = 0; i < t.size() && t[i] >= '0' && t[i] <= '9'; ++i) v = v * 10 + (t[i] - '0');
    return v;
}

static long IniNum(const char* sec, const char* key, long def) {
    return (long)GetPrivateProfileIntA(sec, key, (INT)def, g_iniPath);
}

static double IniDbl(const char* sec, const char* key, double def) {
    char defText[64];
    std::snprintf(defText, sizeof(defText), "%g", def);
    char buf[128] = {0};
    GetPrivateProfileStringA(sec, key, defText, buf, sizeof(buf), g_iniPath);
    return std::strtod(buf, nullptr);
}

static bool IniFlag(const char* sec, const char* key, bool def) {
    std::string v = IniStr(sec, key, def ? "1" : "0");
    for (char& ch : v)
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    return v == "1" || v == "true" || v == "yes" || v == "on";
}

static bool LoadCfg(Cfg& c) {
    // v0.9.34：[game] 段的 base / next_off / cell_off / cell_mode / node_size / max_nodes
    // 已不再读取（箱表按连续数组读，配置在 [map]）。

    // [diag] slots = 0x0087F940,0x0087F8C0,...  —— 逗号/空格分隔，最多 8 个
    // 目的：把候选地址的原始值直接打到日志里，一眼看出哪个位置才像「指针槽」。
    {
        std::string ds = IniStr("diag", "slots", "");
        std::uint32_t cur = 0;
        bool have = false;
        for (std::size_t i = 0; i <= ds.size(); ++i) {
            const char ch = (i < ds.size()) ? ds[i] : ',';
            if (ch == ',' || ch == ' ' || ch == '\t' || ch == ';') {
                if (have && c.diagSlots.size() < 8) c.diagSlots.push_back(cur);
                cur = 0;
                have = false;
                if (ch == ';') break;   // 分号之后当注释，不再解析
            } else {
                int d = -1;
                if (ch >= '0' && ch <= '9') d = ch - '0';
                else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
                else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
                if (d >= 0) { cur = (cur << 4) | (std::uint32_t)d; have = true; }
            }
        }
    }

    c.tankAddr = (std::uint32_t)IniNum("tank", "addr", (long)c.tankAddr);
    c.offX = (int)IniNum("tank", "off_x", c.offX);
    c.offY = (int)IniNum("tank", "off_y", c.offY);
    // v0.9.53：TechReader 实测的格坐标 / 血量 / 单位列表
    c.cellOff = (int)IniNum("tank", "cell_off", c.cellOff);
    c.hpOff = (int)IniNum("tank", "hp_off", c.hpOff);
    c.footArray = (std::uint32_t)IniNum("units", "foot_array", (long)c.footArray);
    c.footCountOff = (int)IniNum("units", "count_off", c.footCountOff);
    c.unitListMax = (int)IniNum("units", "max", c.unitListMax);
    c.dumpUnits = IniFlag("units", "dump", c.dumpUnits);

    c.radius = (int)IniNum("search", "radius", c.radius);
    std::string mt = IniStr("search", "metric", "chebyshev");
    c.metric = mt == "manhattan" ? kManhattan : (mt == "euclid" ? kEuclid : kCheb);

    std::string od = IniStr("pick", "order", "nearest");
    c.order = od == "list" ? 1 : 0;
    c.timeoutSec = IniDbl("pick", "timeout", c.timeoutSec);
    c.reissueSec = IniDbl("pick", "reissue", c.reissueSec);
    c.blackTtlSec = IniDbl("pick", "black_ttl", c.blackTtlSec);

    c.patrolEnable = IniFlag("patrol", "enable", c.patrolEnable);
    c.patrolDir = IniStr("patrol", "dir", "random");
    c.patrolSteps = (int)IniNum("patrol", "steps", c.patrolSteps);
    c.patrolSpeed = IniDbl("patrol", "speed", c.patrolSpeed);
    c.patrolAvoidBack = IniFlag("patrol", "avoid_backtrack", c.patrolAvoidBack);
    c.patrolPauseSec = IniDbl("patrol", "pause", c.patrolPauseSec);

    c.execVtOff = (int)IniNum("exec", "moveto_vt_off", c.execVtOff);
    c.write = IniFlag("exec", "write", c.write);
    c.intervalSec = IniDbl("exec", "interval", c.intervalSec);

    // v0.5.0：[trigger] 警戒触发
    c.guardOff = (int)IniNum("trigger", "mission_off", c.guardOff);
    c.guardValA = (int)IniNum("trigger", "guard_val_a", c.guardValA);
    c.guardValB = (int)IniNum("trigger", "guard_val_b", c.guardValB);
    c.requireTank = IniFlag("trigger", "require_tank", c.requireTank);
    c.selectAddr = (std::uint32_t)IniNum("trigger", "select_addr", (long)c.selectAddr);
    c.requireSelected = IniFlag("trigger", "require_selected", c.requireSelected);
    c.requireGuard = IniFlag("trigger", "require_guard", c.requireGuard);

    // v0.5.1：[map] 箱子槽位（结构来自 GrizzlyCrateBot 实测）
    c.mapObj = (std::uint32_t)IniNum("map", "map_obj", (long)c.mapObj);
    c.crateOff = (int)IniNum("map", "crate_off", c.crateOff);
    c.crateStride = (int)IniNum("map", "crate_stride", c.crateStride);
    c.crateCellOff = (int)IniNum("map", "crate_cell_off", c.crateCellOff);
    c.crateSlots = (int)IniNum("map", "crate_slots", c.crateSlots);
    c.crateCount = (int)IniNum("map", "crate_count", c.crateCount);
    c.dumpCandidates = (int)IniNum("map", "dump_candidates", c.dumpCandidates);
    c.dumpTable = (int)IniNum("map", "dump_table", c.dumpTable);
    c.xyShift = (int)IniNum("map", "xy_shift", c.xyShift);
    c.xySwap = (int)IniNum("map", "xy_swap", c.xySwap);
    c.calibrateBase = (std::uint32_t)IniNum("map", "calibrate_base", (long)c.calibrateBase);
    {
        const std::string tl = IniStr("map", "table_layout", "script");
        c.tableLayout = (tl == "array") ? 2 : ((tl == "legacy") ? 1 : ((tl == "script") ? 0 : 2));
    }
    c.findTable = IniFlag("map", "find_table", c.findTable != 0) ? 1 : 0;
    c.findWaitSec = (int)IniNum("map", "find_wait_sec", c.findWaitSec);
    {
        const std::string im = IniStr("ingame", "mode", "auto");
        c.ingameMode = (im == "always") ? 2 : ((im == "hotkey") ? 1 : 0);
    }
    c.ingameHotkey = (std::uint32_t)IniNum("ingame", "hotkey", (long)c.ingameHotkey);
    c.calibMode = (int)IniNum("map", "calibrate_mode", c.calibMode);
    c.calibDelayMs = (int)IniNum("map", "calibrate_delay_ms", c.calibDelayMs);
    c.calibWaitSec = (int)IniNum("map", "calibrate_wait_sec", c.calibWaitSec);
    c.crateScanMs = (int)IniNum("map", "crate_scan_ms", c.crateScanMs);
    c.mapObjIsPtr = IniFlag("map", "map_obj_is_ptr", c.mapObjIsPtr);
    c.rebaseEnable = IniFlag("game", "rebase", c.rebaseEnable);
    c.selfHookEnable = IniFlag("selfhook", "enable", c.selfHookEnable);
    c.selfHookTarget = (std::uint32_t)IniNum("selfhook", "target", (long)c.selfHookTarget);
    c.selfHookScanReloc = IniFlag("selfhook", "scan_reloc", c.selfHookScanReloc);
    c.autoScan = IniFlag("map", "autoscan", c.autoScan);
    c.mapW = (int)IniNum("map", "map_w", c.mapW);
    c.mapH = (int)IniNum("map", "map_h", c.mapH);
    if (c.mapW < 16) c.mapW = 16;
    if (c.mapH < 16) c.mapH = 16;
    g_mapW = c.mapW;
    g_mapH = c.mapH;

    // v0.5.2：候选偏移列表（逗号/空格分隔），空则只用 crate_off 单值
    c.crateOffCands.clear();
    {
        const std::string offsStr = IniStr("map", "crate_offs", "");
        size_t i = 0;
        while (i < offsStr.size() && c.crateOffCands.size() < 4) {
            while (i < offsStr.size() &&
                   (offsStr[i] == ' ' || offsStr[i] == '\t' || offsStr[i] == ',')) ++i;
            if (i >= offsStr.size()) break;
            size_t j = i;
            while (j < offsStr.size() && offsStr[j] != ',' && offsStr[j] != ' ' && offsStr[j] != '\t') ++j;
            const int v = ParseIntAuto(offsStr.substr(i, j - i));
            if (v > 0) c.crateOffCands.push_back(v);
            i = j;
        }
    }

    // v0.9.5：解析 crate_combos = 0x15C:0x14:0x08, 0x158:0x14:0x0C, ...
    // 每项是「偏移:步长:格内偏移」，最多 8 组。空则退回「偏移列表 × 全局 stride/cell」的老路。
    c.comboOff.clear();
    c.comboStride.clear();
    c.comboCell.clear();
    {
        const std::string combosStr = IniStr("map", "crate_combos", "");
        size_t i = 0;
        while (i < combosStr.size() && c.comboOff.size() < 8) {
            while (i < combosStr.size() &&
                   (combosStr[i] == ' ' || combosStr[i] == '\t' || combosStr[i] == ',')) ++i;
            if (i >= combosStr.size()) break;
            size_t j = i;
            while (j < combosStr.size() && combosStr[j] != ',' && combosStr[j] != ' ' && combosStr[j] != '\t') ++j;
            const std::string item = combosStr.substr(i, j - i);
            const size_t c1 = item.find(':');
            const size_t c2 = (c1 == std::string::npos) ? std::string::npos : item.find(':', c1 + 1);
            if (c1 != std::string::npos && c2 != std::string::npos) {
                const int a = ParseIntAuto(item.substr(0, c1));
                const int b = ParseIntAuto(item.substr(c1 + 1, c2 - c1 - 1));
                const int d = ParseIntAuto(item.substr(c2 + 1));
                if (a > 0 && b > 0 && d >= 0) {
                    c.comboOff.push_back(a);
                    c.comboStride.push_back(b);
                    c.comboCell.push_back(d);
                }
            }
            i = j;
        }
    }

    c.resumeAddr = (std::uint32_t)IniNum("hook", "resume_addr", (long)c.resumeAddr);
    c.vanillaCall = (std::uint32_t)IniNum("hook", "vanilla_call", (long)c.vanillaCall);

    c.logPerSec = (int)IniNum("log", "per_sec", c.logPerSec);
    c.maxLogLines = (int)IniNum("log", "max_lines", c.maxLogLines);

    if (c.radius < 0) c.radius = 0;
    if (c.intervalSec < 0.05) c.intervalSec = 0.05;
    if (c.logPerSec < 0) c.logPerSec = 0;
    if (c.maxLogLines < 0) c.maxLogLines = 0;
    return true;
}

static Cfg g_cfg;

// v0.8.4：算出 delta 并落一行日志。幂等；rebase=off 时 delta 恒为 0。
// 必须在 LoadCfg 之后调用（要读 g_cfg.rebaseEnable），必须在任何 Reb() 使用之前。
static void EnsureRebase() {
    if (InterlockedCompareExchange(&g_deltaReady, 1, 0) != 0) return;

    const std::uintptr_t base = (std::uintptr_t)GetModuleHandleA(nullptr);
    const std::intptr_t delta = (std::intptr_t)base - (std::intptr_t)0x400000;
    g_addrDelta = g_cfg.rebaseEnable ? (LONG)delta : 0;

    char buf[300];
    std::snprintf(buf, sizeof(buf),
                  "rebase: base=0x%08X delta=%s%X（%s）| map_obj 0x%08X → 0x%08X | select 0x%08X → 0x%08X",
                  (unsigned)base, delta < 0 ? "-" : "+",
                  (unsigned)(delta < 0 ? -delta : delta),
                  !g_cfg.rebaseEnable ? "rebase=off，用原值"
                                      : (delta == 0 ? "base 就是 0x400000，无需换算"
                                                    : "已重定位，全部静态 VA 按 delta 换算"),
                  g_cfg.mapObj, Reb(g_cfg.mapObj),
                  g_cfg.selectAddr, Reb(g_cfg.selectAddr));
    RawLog(buf);
}

// v0.6.2：ActiveTankAddr 的实现挪到 g_cfg 之后 —— 它要读 g_cfg.tankAddr，
// 原来定义在 g_cfg 之前，MSVC 报 C2065: 'g_cfg': undeclared identifier。
static std::uint32_t ActiveTankAddr() {
    const std::uint32_t g = (std::uint32_t)InterlockedCompareExchange(&g_guardUnit, 0, 0);
    if (g) return g;
    // v0.9.8：hook 见过的单位（回调不再自己跑逻辑，只把地址交出来）
    const std::uint32_t h = (std::uint32_t)InterlockedCompareExchange(&g_hookUnit, 0, 0);
    if (h) return h;
    if (g_cfg.tankAddr) return g_cfg.tankAddr;
    // v0.9.53：都没有时用「当前选中单位」—— TechReader 实测的那个槽。
    // 无 hook 环境下选中坦克即可驱动，不必每局手填 unit 地址。
    if (g_cfg.selectAddr) {
        std::uint32_t sel = 0;
        if (SafeRead32(g_cfg.selectAddr, &sel) && sel > 0x10000) return sel;
        if (SafeRead32(Reb(g_cfg.selectAddr), &sel) && sel > 0x10000) return sel;
    }
    return 0;
}

// ============================================================
// 箱子表（指针槽 → 链表）
// ============================================================

struct Crate {
    std::uint32_t addr = 0;
    int cell = -1;
};

// ============================================================
// v0.5.1：箱子在 MapClass 的槽位数组里，不在链表里
//
// 依据用户提供的 GrizzlyCrateBot.cpp 实测：MapClass 对象本体 0x0087F7E8，
// 箱子数组候选偏移 0x15C / 0x158 / 0x170，stride 0x10，
// 槽内 +0x0C 是格坐标（u32：低 16 位 = x，高 16 位 = y，0xFFFFFFFF = 空槽），
// 共 0x100 个槽。所以此前按「链头 + next」读永远读不到 —— 结构本身就不对。
// ============================================================

struct MapPick {
    std::uint32_t base = 0;
    int off = 0;
    int valid = 0;   // 有效坐标槽数
    int uniq = 0;    // 去重后格数
    int dup = 0;     // 重复格数
    int score = -1;  // 去重优先、重复扣分（GrizzlyCrateBot 的思路）
    // v0.9.5：一组「偏移 / 步长 / 格内偏移」必须整体匹配，单独看偏移会误判。
    int stride = 0;
    int cellOff = 0;
};

// v0.9.5：把 stride / cellOff 参数化 —— 实机数据显示 0x15C 与 0x170 相差 0x14，
// 格坐标落在槽内 +0x08（0082008A → x=130,y=138），而我们此前一直按 stride=0x10、
// cell=+0x0C 去读，取到的正好是 FFFFFFFF（空标记），于是每拍都报「槽位全空」。
static bool ScanMapAtV(std::uint32_t base, int off, int stride, int cellOff,
                       std::vector<Crate>& out, MapPick& pick) {
    if (!base || off <= 0 || stride <= 0 || g_cfg.crateSlots <= 0) return false;
    std::vector<Crate> tmp;
    std::map<int, int> cnt;
    for (int i = 0; i < g_cfg.crateSlots; ++i) {
        const std::uint32_t p = base + (std::uint32_t)off +
                                (std::uint32_t)i * (std::uint32_t)stride +
                                (std::uint32_t)cellOff;
        std::uint32_t v = 0;
        if (!SafeRead32(p, &v)) continue;
        if (v == 0xFFFFFFFFu) continue;
        const int x = (int)(v & 0xFFFF);
        const int y = (int)((v >> 16) & 0xFFFF);
        if (!ValidXy(Pos(x, y))) continue;
        const int c = XyCell(x, y);
        ++cnt[c];
        tmp.push_back(Crate{p, c});
    }
    pick.base = base;
    pick.off = off;
    pick.stride = stride;
    pick.cellOff = cellOff;
    pick.valid = (int)tmp.size();
    pick.uniq = (int)cnt.size();
    pick.dup = pick.valid - pick.uniq;
    pick.score = pick.uniq * 10 - pick.dup * 5;
    if (pick.uniq > 0) out.swap(tmp);
    return pick.uniq > 0;
}

// 旧签名保留：用 ini 里的全局 stride / cell_off
static bool ScanMapAt(std::uint32_t base, int off, std::vector<Crate>& out, MapPick& pick) {
    return ScanMapAtV(base, off, g_cfg.crateStride, g_cfg.crateCellOff, out, pick);
}

// ============================================================
// v0.9.12：全内存搜索「箱子表候选」——不依赖任何固定偏移
//
// 依据：宝箱格的编码是 u32（低 16 位 = x，高 16 位 = y）。
// 步骤：① 线性扫出所有「解出来像合法格」的 u32（x,y 都在 1..mapW/H-1）；
//       ② 按位置聚类：真实槽阵列里的这些 u32 会以 stride(0x14 或 0x10) 等距排列，
//          于是「位置 - 0x08 - k*stride」会大量指向同一个 base；
//       ③ 取支持数最高的几个 base，读 32 个槽把示例坐标打出来，供人工对照游戏里的箱子。
// 扫描函数只用 POD（可包 __try），聚类函数用 vector —— 避免 C2712。
// ============================================================
static std::uint32_t g_hitPos[16384];   // v0.9.21：4096 太少，三轮都满额
static int g_hitN = 0;

// v0.9.14：一个 DWORD 的 4 个字节全在可打印 ASCII 范围内 → 大概率是文本片段。
// 上一版把文本数据当成格坐标，日志里出现 (105,110)="in"、(97,112)="ap"、(45,97)="-a"
// 这类伪坐标，且候选 base 全落在 0x0004xxxx 的 PE 头/资源区。
static bool LooksLikeAsciiText(std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        const unsigned char c = (unsigned char)((v >> (8 * i)) & 0xFF);
        if (c < 0x20 || c > 0x7E) return false;
    }
    return true;
}

// ============================================================
// v0.9.15：顺着 "Crate at %d,%d" 格式串反查引用，定位真正的箱子结构。
// 依据用户提供的反汇编片段：
//     movsx ecx, word ptr [esi+26h]   ; Y
//     movsx edx, word ptr [esi+24h]   ; X
//     push  ecx / push edx / push 0081CFAC
// 格式串在 .rdata，壳一般不动它；找到字符串 VA，再找把该 VA 立刻数压栈的
// 「push imm32」指令（68 xx xx xx xx），命中的函数就是箱子遍历函数，
// 它前面的 movsx/movzx word [reg+disp] 里的 disp 就是槽内真实偏移。
// ============================================================
static bool ByteSeqMatchAt(const unsigned char* p, const char* pat, int n) {
    for (int i = 0; i < n; ++i) {
        if ((char)p[i] != pat[i]) return false;
    }
    return true;
}

// ============================================================
// v0.9.30：判断地址是否落在本 DLL 自身映像内。
// 必须跳过自己 —— kPat 这 8 个特征字节就存在本 DLL 的只读数据里，
// 不排除的话扫描必然命中自己：实机日志 `code: 命中 @ 0x7A025F80`，
// 而本次运行 pin: base=0x7A000000，命中点完全落在 DLL 内部，
// 后面 4 段 dump 打出来的也全是本 DLL 的日志字符串。
// ============================================================
static bool IsSelfModuleAddress(std::uint32_t a) {
    const std::uintptr_t b = (std::uintptr_t)g_hinst;
    if (!b || !a) return false;
    const std::uintptr_t p = (std::uintptr_t)a;
    if (p < b) return false;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)b;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const IMAGE_NT_HEADERS32* nt =
        (const IMAGE_NT_HEADERS32*)(b + (std::uintptr_t)(unsigned)dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const std::uintptr_t sz = (std::uintptr_t)nt->OptionalHeader.SizeOfImage;
    return (sz != 0) && (p < b + sz);
}

// 全内存搜一段字节序列，返回命中数（地址写进 out，最多 outMax 个）。
// 只扫 COMMIT 且可读的区域；单区最多看 64MB，避免撞上超大映射卡住。
static int FindByteSeq(const char* pat, int patLen, std::uint32_t* out, int outMax) {
    if (patLen <= 0 || outMax <= 0) return 0;
    static unsigned char buf[0x100000 + 64];
    int found = 0;
    // v0.9.16：起点必须是 0x00400000（gamemd.exe 映像基址）。
    // v0.9.14 曾抬到 0x01000000，结果把 0x0081CF10 的格式串、0x0048256F 的 push
    // 指令、0x0087F7E8 的箱子数据段全部排除在扫描范围外 —— 一个字节都扫不到。
    std::uintptr_t addr = 0x00400000;
    while (addr < 0x7FFF0000 && found < outMax) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi))) { addr += 0x1000; continue; }
        const std::uintptr_t base = (std::uintptr_t)mbi.BaseAddress;
        const std::uintptr_t end = base + mbi.RegionSize;
        const DWORD pr = mbi.Protect;
        const bool readable = (mbi.State == MEM_COMMIT) &&
            (pr & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                   PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
        if (!readable) { addr = end > addr ? end : addr + 0x1000; continue; }

        const std::uintptr_t lim = (end - base > 0x4000000u) ? base + 0x4000000u : end;
        std::uintptr_t q = base;
        while (q < lim && found < outMax) {
            std::size_t want = (std::size_t)((lim - q) > 0x100000u ? 0x100000u : (lim - q));
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)q, buf, want, &got) || got < (SIZE_T)patLen) {
                q += want ? want : 0x1000;
                continue;
            }
            for (std::size_t i = 0; i + (std::size_t)patLen <= got; ++i) {
                if (ByteSeqMatchAt(buf + i, pat, patLen)) {
                    // v0.9.30：命中落在本 DLL 里就不算 —— 特征字节本身就在自己的只读数据中
                    if (IsSelfModuleAddress((std::uint32_t)(q + i))) continue;
                    out[found++] = (std::uint32_t)(q + i);
                    if (found >= outMax) break;
                }
            }
            q += got;
        }
        addr = end > addr ? end : addr + 0x1000;
    }
    return found;
}

// v0.9.21：按 16 字节一行 dump 内存。反查命中点若自动解析不出 movsx，
// 就靠这段原始字节人工读出指令与 disp（实机 xref @ 0x0246F714 就属于这种情况）。
static void DumpHex(const char* tag, std::uint32_t addr, int want) {
    if (want <= 0) return;
    if (want > 256) want = 256;
    unsigned char m[256];
    SIZE_T got = 0;
    char b[280];
    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)addr, m,
                           (SIZE_T)want, &got) || got == 0) {
        std::snprintf(b, sizeof(b), "%s: 0x%08X 读取失败", tag, (unsigned)addr);
        RawLog(b);
        return;
    }
    for (int off = 0; off < (int)got; off += 16) {
        int n = std::snprintf(b, sizeof(b), "%s: 0x%08X |", tag,
                              (unsigned)(addr + (std::uint32_t)off));
        for (int i = 0; i < 16 && off + i < (int)got; ++i) {
            n += std::snprintf(b + n, sizeof(b) - (size_t)n, " %02X", m[off + i]);
        }
        RawLog(b);
    }
}

static void XrefCrateFormatString() {
    static bool s_done = false;
    if (s_done) return;
    s_done = true;

    static const char kFmt[] = "Crate at %d,%d";
    // v0.9.22：不再要求结尾 NUL。实机 CE 截图显示真实字符串是
    //   "Crate at %d,%d contains explosives"（0x0081CFAC 起）
    // 第 15 字节是空格而不是 0，旧写法（含 NUL 的 16 字节模式）根本匹配不到，
    // 只命中了 0x7B1E3C10 那份恰好以 NUL 结尾的独立副本 —— 那里没有 movsx 上下文。
    const int kLen = (int)(sizeof(kFmt) - 1);       // 14 字节，纯前缀
    std::uint32_t strHit[4] = {0, 0, 0, 0};
    char b[300];

    RawLog("str: 搜索范围 0x00400000 ~ 0x7FFF0000（含 gamemd.exe 映像与箱子数据段）");
    const int sn = FindByteSeq(kFmt, kLen, strHit, 4);
    if (sn == 0) {
        RawLog("str: 没搜到 \"Crate at %%d,%%d\"（可能被壳加密或存在别处），退回内存结构扫描");
        return;
    }
    for (int i = 0; i < sn; ++i) {
        std::snprintf(b, sizeof(b), "str: 找到 \"Crate at %%d,%%d\" @ 0x%08X", (unsigned)strHit[i]);
        RawLog(b);
    }

    int xrefN = 0;
    for (int i = 0; i < sn && xrefN < 4; ++i) {
        char pat[5];
        pat[0] = (char)0x68;                        // push imm32
        std::memcpy(pat + 1, &strHit[i], 4);
        std::uint32_t xh[4] = {0, 0, 0, 0};
        const int xn = FindByteSeq(pat, 5, xh, 4);
        for (int k = 0; k < xn && xrefN < 4; ++k) {
            ++xrefN;
            std::snprintf(b, sizeof(b), "xref: 命中 @ 0x%08X  push 0x%08X（格式串）",
                          (unsigned)xh[k], (unsigned)strHit[i]);
            RawLog(b);

            // v0.9.21：实机日志（21:54:30）显示 xref 命中 0x0246F714，但回溯 96 字节
            // 解析不出 movsx —— 那段可能用的是 66 8B（mov word）或带 SIB 的寻址，
            // 也可能命中的字节序列根本不是指令。先把原始字节 dump 出来，
            // 自动解析失败时也能人工读出 disp。
            const std::uint32_t back = (xh[k] > 256u) ? (xh[k] - 256u) : 0u;
            DumpHex("xref-code", back, 256);
            DumpHex("xref-push", xh[k], 32);

            unsigned char code[256];
            SIZE_T got = 0;
            if (ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)back, code, 256, &got) && got >= 32) {
                const int cn = (int)got;
                for (int q = 0; q + 9 < cn; ++q) {
                    int pl = 0;
                    const char* kind = 0;
                    if (code[q] == 0x0F && (code[q + 1] == 0xBF || code[q + 1] == 0xB7)) {
                        pl = 2; kind = (code[q + 1] == 0xBF) ? "movsx word" : "movzx word";
                    } else if (code[q] == 0x66 && (code[q + 1] == 0x8B || code[q + 1] == 0x89)) {
                        pl = 2; kind = "mov word";
                    } else if (code[q] == 0x8B || code[q] == 0x89) {
                        pl = 1; kind = "mov dword";
                    }
                    if (pl == 0) continue;
                    const unsigned char modrm = code[q + pl];
                    const int mod = (modrm >> 6), rm = (modrm & 7);
                    int doff = q + pl + 1;
                    if (rm == 4) {                       // 带 SIB
                        ++doff;
                        if (mod == 0) continue;          // [reg*scale] 无 disp
                    }
                    int dlen = 0;
                    if (mod == 1) dlen = 1;
                    else if (mod == 2) dlen = 4;
                    else if (mod == 0 && rm == 5) dlen = 4;
                    else continue;
                    if (doff + dlen > cn) continue;
                    std::int32_t disp = 0;
                    if (dlen == 1) disp = (std::int8_t)code[doff];
                    else std::memcpy(&disp, code + doff, 4);
                    if (disp < 0 || disp > 0x800) continue;
                    std::snprintf(b, sizeof(b),
                                  "xref: 附近 %s [reg+0x%X]（指令 @ 0x%08X）→ 该 disp 可能是槽内偏移",
                                  kind, (unsigned)disp, (unsigned)(back + (std::uint32_t)q));
                    RawLog(b);
                }
            }
        }
    }
    if (xrefN == 0) {
        RawLog("xref: 字符串找到了，但没有 push 0x...... 直接引用它（可能走 lea/寄存器间接），"
               "把上面 str: 给的地址发我，我再加搜 lea 与 4 字节立即数两种形式");
    } else {
        RawLog("xref: 上面 movsx/movzx 的 disp 即槽内真实偏移；把它填进 [map] crate_off、crate_cell_off 填 0 后重启");
    }
}

static void ScanRegionsForHits() {
    g_hitN = 0;
    MEMORY_BASIC_INFORMATION mbi;
    // v0.9.16：起点回到 0x00400000。v0.9.14 抬到 0x01000000 会把游戏自己的
    // .text/.rdata/.data（0x00401000 起）和 0x0087F7E8 附近的箱子数据全部漏掉。
    // 低地址噪声（0x0004xxxx 的 PE 头文本）改由「ASCII 文本过滤 + 256 槽结构验证」解决。
    std::uintptr_t addr = 0x00400000;
    while (addr < 0x7FFF0000 && g_hitN < 16384) {
        if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) != sizeof(mbi)) break;
        const std::uintptr_t rb = (std::uintptr_t)mbi.BaseAddress;
        const std::uintptr_t rs = (std::uintptr_t)mbi.RegionSize;
        if (!rs) break;
        const DWORD pr = mbi.Protect;
        const bool readable = (mbi.State == MEM_COMMIT) &&
            (pr & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                   PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
        if (readable && rs <= 0x4000000) {
            const std::uint32_t* q = (const std::uint32_t*)rb;
            const std::uintptr_t n = rs / 4;
            __try {
                for (std::uintptr_t i = 0; i < n && g_hitN < 16384; ++i) {
                    const std::uint32_t v = q[i];
                    const int x = (int)(v & 0xFFFF), y = (int)((v >> 16) & 0xFFFF);
                    if (x > 0 && x < g_mapW && y > 0 && y < g_mapH && !LooksLikeAsciiText(v) &&
                        !IsSelfModuleAddress((std::uint32_t)(rb + i * 4)))   // v0.9.30：别把自己数据当候选
                        g_hitPos[g_hitN++] = (std::uint32_t)(rb + i * 4);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                // 该块读保护有问题，跳过
            }
        }
        const std::uintptr_t nx = rb + rs;
        if (nx <= addr) break;
        addr = nx;
    }
}

// ============================================================
// v0.9.22：直接搜「箱子遍历代码」的特征字节，绕开字符串定位。
// 依据用户 CE 截图（2026-12-08 22:51，0x00482559 起）：
//    0F BF 4E 26   movsx ecx, word ptr [esi+26h]   ; Y
//    0F BF 56 24   movsx edx, word ptr [esi+24h]   ; X
//    51 / 52 / 68 ACCF8100                          ; push ecx / push edx / push 0081CFAC
// 这 8 个字节（含两条 movsx）在整个进程里几乎不可能出现第二处，比搜字符串可靠：
// 字符串有 10 个变体（napalm/explosives/money/…），且都以空格续写，不以 NUL 收尾。
// 命中后把前后 512 字节 dump 出来 —— 循环头（mov esi, ... / add esi, imm）就在其中，
// 那是槽基址与 stride 的唯一来源。
// ============================================================
// v0.9.23：从命中点往前找函数序言（push ebp; mov ebp,esp / sub esp,imm）。
// CE 截图（0x004824F2 起）显示命中点位于函数中段，esi 是函数入口传进来的对象指针，
// 要拿「箱子对象从哪来」必须回到函数开头看参数与 esi 的来源。
static std::uint32_t FindFnPrologue(std::uint32_t from, int back) {
    if (back <= 0 || back > 2048) back = 2048;
    const std::uint32_t start = (from > (std::uint32_t)back) ? (from - (std::uint32_t)back) : 0u;
    static unsigned char buf[2048];
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)start, buf,
                           (SIZE_T)back, &got) || got < 8) {
        return 0;
    }
    for (int i = (int)got - 3; i >= 0; --i) {
        if (buf[i] == 0x55 && buf[i + 1] == 0x8B && buf[i + 2] == 0xEC) {
            return start + (std::uint32_t)i;              // push ebp; mov ebp,esp
        }
        if (buf[i] == 0x83 && buf[i + 1] == 0xEC) {
            return start + (std::uint32_t)i;              // sub esp,imm8
        }
        if (buf[i] == 0x81 && buf[i + 1] == 0xEC) {
            return start + (std::uint32_t)i;              // sub esp,imm32
        }
    }
    return 0;
}

static void ScanCrateCodePatterns() {
    static bool s_done = false;
    if (s_done) return;
    s_done = true;

    static const char kPat[] = {
        (char)0x0F, (char)0xBF, (char)0x4E, (char)0x26,
        (char)0x0F, (char)0xBF, (char)0x56, (char)0x24
    };
    std::uint32_t h[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    char b[300];
    const int n = FindByteSeq(kPat, 8, h, 8);
    if (n == 0) {
        RawLog("code: 没搜到 movsx ecx,[esi+26]+movsx edx,[esi+24] 这 8 字节 —— "
               "偏移可能与 CE 截图不同，改用字符串反查结果");
        return;
    }
    for (int i = 0; i < n; ++i) {
        std::snprintf(b, sizeof(b),
                      "code: 命中 @ 0x%08X（movsx ecx,[esi+26] / movsx edx,[esi+24]）", (unsigned)h[i]);
        RawLog(b);
        // v0.9.23：命中点前后的覆盖范围扩到 1024 字节，并定位函数序言 ——
        // CE 截图证明命中点（0x00482565）在函数中段，真正的入口在 0x004824F2 之上，
        // 「箱子对象从哪来」只可能在入口附近（esi/参数初始化）看到。
        const std::uint32_t back = (h[i] > 1024u) ? (h[i] - 1024u) : 0u;
        DumpHex("code-a", back, 256);
        DumpHex("code-b", back + 256u, 256);
        DumpHex("code-c", back + 512u, 256);
        DumpHex("code-d", back + 768u, 256);
        DumpHex("code-hit", h[i], 64);
        const std::uint32_t fn = FindFnPrologue(h[i], 2048);
        if (fn) {
            std::snprintf(b, sizeof(b),
                          "code: 函数入口约 0x%08X（命中点往前 %d 字节内最近的序言）",
                          (unsigned)fn, (int)(h[i] - fn));
            RawLog(b);
            DumpHex("code-fn", fn, 256);
        } else {
            RawLog("code: 往前 2048 字节没找到函数序言，入口可能更远；"
                   "请在 CE 里从命中点往上翻到函数开头截图");
        }
    }
    RawLog("code: 在 code-a/code-b 里找槽基址与 stride —— "
           "8B F0=mov esi,eax / 8B 35 xx=mov esi,[abs] / 8D 34 ..=lea esi,[..] / "
           "83 C6 xx=add esi,imm / 8B 34 8D xx=mov esi,[ecx*4+abs]");
}

// ============================================================
// v0.9.24：由「格坐标命中地址」反推箱子对象数组的 base 与 stride。
// 依据用户 CE 断点实测（2026-12-08 23:11）：
//     ESI = 0x1C36DEB0（箱子对象），EAX=0x89=137(Y)，ECX=0x5D=93(X)
//     0x00482465  0F BF 46 26  movsx eax, word [esi+26]   ; Y
//     0x00482469  0F BF 4E 24  movsx ecx, word [esi+24]   ; X
// 说明 X@+0x24、Y@+0x26 各一个 WORD，两者连写正好是一个 DWORD（低16=X、高16=Y）——
// 与 ScanRegionsForHits 记录的「格坐标 DWORD」是同一个字段。
// 因此：命中地址 - 0x24 = 对象起始地址；一批对象之间应当等差，那个差值就是 stride。
// ============================================================
// ============================================================
// v0.9.25：给定箱表基址，自动试出 stride 与格坐标在槽内的偏移。
// 依据用户 CE 内存视图（2026-12-09 00:28）：
//     AllocationBase=00400000  基址=0087F000  大小=23000  模块=gamemd.exe
//     0x0087F940 那一屏：0x07D2B518 每 16 字节重复（像指针）、52 19 / E0 14 像 ID，
//     都不像格坐标（坐标应是 1..512 的 WORD 对）→ stride 与坐标偏移只能靠试。
// 判据：256 槽里能读出「x,y 都在 1..地图尺寸」的组合才计分，取得分最高者。
// 基址读不到（还没进对局）时不置 s_done，留给下一轮扫描重试。
// ============================================================
// ============================================================
// v0.9.28：整块探针 —— 判断 0x0087F940 起 24KB 内有没有任何非零 DWORD。
// 不依赖 stride/cell（最大 stride 0x60 × 256 槽 = 0x6000，覆盖全部候选），
// 于是「整块全 0」就等价于「加载中被清零 / 箱子还没生成」。
// 返回 0=全零 1=有值 -1=读不到；*pNonZero 交出非零 DWORD 个数。
// ============================================================
// v0.9.32：CE 脚本里是 getAddress("gamemd.exe") + 0x47F940 ——
// 也就是「模块基址 + 0x47F940」，不是绝对地址 0x0087F940。
// 加壳/重定位后两者会不同，写死绝对地址正是之前一直读不到的根源之一。
static std::uint32_t CrateTableScriptBase() {
    static std::uint32_t s_base = 0;
    static bool s_logged = false;
    if (!s_base) {
        const HMODULE byName = GetModuleHandleA("gamemd.exe");   // v0.9.42：按名字取
        const HMODULE byMain = GetModuleHandleA(nullptr);
        const std::uint32_t mod = byName ? (std::uint32_t)(std::uintptr_t)byName
                                         : (std::uint32_t)(std::uintptr_t)byMain;
        s_base = mod ? (mod + 0x47F940u) : 0u;
        if (!s_logged) {
            s_logged = true;
            char lb[340];
            std::snprintf(lb, sizeof(lb),
                          "base: GetModuleHandleA(\"gamemd.exe\")=0x%08X%s | 主模块=0x%08X | 箱表基址=%s0x%08X（RVA 0x47F940）",
                          (unsigned)(std::uintptr_t)byName,
                          byName ? "" : "（取不到→回退主模块）",
                          (unsigned)(std::uintptr_t)byMain,
                          s_base ? "" : "读不到，",
                          (unsigned)s_base);
            RawLog(lb);
        }
    }
    return s_base;
}

// v0.9.31/32：探针、标定、读箱子统一用这个基址。ini calibrate_base 非 0 时以它为准。
static std::uint32_t CrateTableBase() {
    if (g_cfg.calibrateBase) return g_cfg.calibrateBase;
    return CrateTableScriptBase();
}

// 返回：0=全零 1=有值 -1=其它读失败 -2=未提交(RESERVE) -3=已释放(FREE)
static int ProbeCrateTableBlockAt(std::uint32_t base, int* pNonZero) {
    const int kSeg = 0x1000;
    const int kSpan = 0x6000;
    unsigned char seg[0x1000];
    int nz = 0, okSeg = 0;
    for (int off = 0; off < kSpan; off += kSeg) {
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(),
                               (LPCVOID)(std::uintptr_t)(base + (std::uint32_t)off),
                               seg, (SIZE_T)kSeg, &got) || got != (SIZE_T)kSeg)
            continue;
        ++okSeg;
        for (int i = 0; i < kSeg; i += 4) {
            std::uint32_t v = 0;
            std::memcpy(&v, seg + i, 4);
            if (v != 0) ++nz;
        }
    }
    if (pNonZero) *pNonZero = nz;
    if (okSeg == 0) {
        // v0.9.30/31：区分「还没进对局（RESERVE）」「已被释放（FREE）」「已提交但读不到」。
        // 实机日志：v0.9.28 那次 7 拍全是 RESERVE；v0.9.30 这次前 6 拍 RESERVE，
        // 19:36:29 之后变成「读不到」—— 说明那块区域的状态变了，必须分清是哪一种。
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)(std::uintptr_t)base, &mbi, sizeof(mbi)) == sizeof(mbi)) {
            if (mbi.State == MEM_RESERVE) return -2;
            if (mbi.State == MEM_FREE) return -3;
        }
        return -1;
    }
    return (nz == 0) ? 0 : 1;
}

// 用 ini 指定的（或内置的）基址探一次
static int ProbeCrateTableBlock(int* pNonZero) {
    return ProbeCrateTableBlockAt(CrateTableBase(), pNonZero);
}

// ============================================================
// v0.9.31：普查进程内的 PE 映像。
// 依据：主模块 SizeOfImage 只有 0x57000（加壳），而 reloc 在 0x024Axxxx 找到了
// 原版 call 的副本 —— 说明壳很可能把原版 gamemd 解包/映射到了别处。
// 那种情况下箱表就在「那份映像的 base + 0x47F940」，而不是 0x0087F940。
// 这里把每个「ImageBase=0x400000 且 SizeOfImage >= 1MB」的映像列出来，
// 逐个试算箱表地址并报 State / 非零 DWORD 数，最后给出该填的 calibrate_base。
// ============================================================
static int g_imgScanStage = 0;   // 0=没扫过 1=启动后扫过 2=进对局后也扫过

static void ScanImageCandidates(const char* when) {
    char b[320];
    std::snprintf(b, sizeof(b), "img(%s): 开始普查进程内 PE 映像（找壳解包出来的原版 gamemd）", when);
    RawLog(b);

    std::uintptr_t addr = 0x00010000;
    int nImg = 0;
    std::uint32_t best = 0;
    while (addr < 0x7FFF0000 && nImg < 40) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) != sizeof(mbi)) break;
        const std::uintptr_t rb = (std::uintptr_t)mbi.BaseAddress;
        const std::uintptr_t rs = (std::uintptr_t)mbi.RegionSize;
        if (!rs) break;
        const DWORD pr = mbi.Protect;
        if (mbi.State == MEM_COMMIT &&
            (pr & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                   PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
            IMAGE_DOS_HEADER dos;
            SIZE_T got = 0;
            if (ReadProcessMemory(GetCurrentProcess(), (LPCVOID)rb, &dos, sizeof(dos), &got) &&
                got == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
                dos.e_lfanew > 0 && dos.e_lfanew < 0x1000) {
                IMAGE_NT_HEADERS32 nt;
                if (ReadProcessMemory(GetCurrentProcess(),
                                      (LPCVOID)(rb + (std::uintptr_t)(unsigned)dos.e_lfanew),
                                      &nt, sizeof(nt), &got) &&
                    got == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE) {
                    ++nImg;
                    const std::uint32_t ib = (std::uint32_t)nt.OptionalHeader.ImageBase;
                    const std::uint32_t so = (std::uint32_t)nt.OptionalHeader.SizeOfImage;
                    const bool likeGamemd = (ib == 0x00400000u && so >= 0x100000u);
                    std::snprintf(b, sizeof(b), "img(%s): #%d base=0x%08X ImageBase=0x%08X SizeOfImage=0x%X%s",
                                  when, nImg, (unsigned)rb, ib, so, likeGamemd ? "  ← 像原版 gamemd" : "");
                    RawLog(b);
                    if (likeGamemd) {
                        const std::uint32_t th = (std::uint32_t)rb + 0x47F940u;
                        int tnz = 0;
                        const int tst = ProbeCrateTableBlockAt(th, &tnz);
                        MEMORY_BASIC_INFORMATION tb;
                        const char* ss = "?";
                        if (VirtualQuery((LPCVOID)(std::uintptr_t)th, &tb, sizeof(tb)) == sizeof(tb))
                            ss = (tb.State == MEM_COMMIT) ? "COMMIT"
                                 : (tb.State == MEM_RESERVE) ? "RESERVE" : "FREE";
                        const bool usable = (tst >= 0 && tnz > 0);
                        std::snprintf(b, sizeof(b), "img(%s):   箱表候选=0x%08X State=%s 非零DWORD=%d%s",
                                      when, (unsigned)th, ss, tnz,
                                      usable ? "  ← 这里有数据" : "");
                        RawLog(b);
                        if (usable && !best) best = th;
                    }
                }
            }
        }
        const std::uintptr_t nx = rb + rs;
        if (nx <= addr) break;
        addr = nx;
    }
    if (nImg == 0) RawLog("img: 一个 PE 映像都没解析出来（不太正常，把这行发我）");
    if (best) {
        std::snprintf(b, sizeof(b),
                      "img(%s): 建议把 [map] calibrate_base 填成 0x%08X（再重启一次，标定就会在它上面跑）",
                      when, (unsigned)best);
        RawLog(b);
    } else {
        RawLog("img: 没有任何 base+0x47F940 有数据的候选 —— 若你 CE 里在同一地址能看到值，"
               "就说明 CE 附加的进程和本 DLL 注入的不是同一个");
    }
}

// ============================================================
// v0.9.32：按 CE 脚本验证过的真实布局读箱表。
// 依据（用户提供的 CE 脚本，能正确读出坐标）：
//     base   = getAddress("gamemd.exe") + 0x47F940
//     stride = 0x10（每组 16 字节）
//     第 13 字节 = 组内 +0x0C → X；第 15 字节 = 组内 +0x0E → Y（各 1 字节）
//     数组以 FFFFFFFF 结尾
// 注意：「9」不是最多 9 个箱子，那只是这次测试放的数量；
//     长度完全由结尾的 FFFFFFFF 决定，所以这里逐组扫到终止标记为止。
// ============================================================
static bool ReadCratesByScriptLayout(std::vector<Crate>& out, std::string& reason,
                                     std::uint32_t baseOverride = 0) {
    out.clear();
    const std::uint32_t base = baseOverride ? baseOverride : CrateTableBase();
    // v0.9.41：dump 一律打在默认基址（模块基址 + 0x47F940），不跟着候选走 ——
    // v0.9.40 的 tbl-dump 打的是候选 0x0040B758，用户关心的 0x0087F940 反而没落下来。
    const std::uint32_t scriptBase = CrateTableScriptBase();
    const std::uint32_t dumpBase = scriptBase ? scriptBase : base;
    if (!base) { reason = "基址为 0（getAddress(gamemd.exe) 取不到）"; return false; }

    const std::uint32_t kStride = 0x10u;
    const int kMaxSlots = 4096;            // 安全上限：正常几百组内就会撞到终止标记
    std::uint32_t termAddr = 0;
    int termIdx = -1, nRead = 0;
    // v0.9.48：每 20 次读打一轮 crate[i] 行，便于把读出的坐标和地图上的箱子逐个对。
    static volatile LONG s_slotKick = 0;
    const bool wantDump = (g_cfg.dumpCandidates > 0) &&
                          (((InterlockedIncrement(&s_slotKick)) % 20) == 0);

    for (int i = 0; i < kMaxSlots; ++i) {
        const std::uint32_t p = base + (std::uint32_t)i * kStride;
        std::uint32_t tag = 0;
        if (!SafeRead32(p, &tag)) { reason = "组内 4 字节读不到（基址可能无效）"; return false; }
        ++nRead;
        if (tag == 0xFFFFFFFFu) { termAddr = p; termIdx = i; break; }
        // v0.9.49：坐标不在项首，而在 +0x0C 起那 4 字节的第 2、第 4 个字节 —— 用户 CE 实证：
        // 0x0087F940 的「第 13、15 个字节」（项内 +0x0D、+0x0F）是 0x0F 与 0x10，即 X=15、Y=16。
        // 移位写法：X = (w >> 8) & 0xFF、Y = (w >> 24) & 0xFF。旧脚本取 +0x0C/+0x0E 的低字节
        // 行不通（那两位恒为 0）；v0.9.48 把项首 4 字节当坐标也是错的，两版都已撤回。
        if (tag == 0) continue;
        std::uint32_t w = 0;
        if (!SafeRead32(p + 0x0Cu, &w)) continue;
        if (w == 0) continue;                       // 坐标区全 0 = 这项还没写进坐标
        const int sh = (g_cfg.xyShift >= 0 && g_cfg.xyShift <= 24) ? g_cfg.xyShift : 8;
        int xb = (int)((w >> sh) & 0xFFu);
        int yb = (int)((w >> (sh + 16)) & 0xFFu);
        if (g_cfg.xySwap) { const int t = xb; xb = yb; yb = t; }
        if (xb == 0xFF || yb == 0xFF) continue;        // 与 CE 脚本相同的过滤
        const Pos q(xb, yb);
        if (!ValidXy(q)) continue;
        Crate c;
        c.addr = p;
        c.cell = XyCell(xb, yb);
        out.push_back(c);
        if (wantDump) {
            char cd[160];
            std::snprintf(cd, sizeof(cd), "crate[%d] 0x%08X = 0x%08X (+0C=%08X) -> (%d,%d)",
                          i, (unsigned)p, (unsigned)tag, (unsigned)w, xb, yb);
            RawLog(cd);
        }
    }

    if (termIdx < 0) {
        // v0.9.37：读失败时已 push 的 4096 组不能被当成箱子（否则 beat 行显示「箱子 4096 个」）。
        out.clear();
        char b2[460];
        std::snprintf(b2, sizeof(b2),
                      "未遇终止标记 FFFFFFFF（读了 %d 组，上限 %d）—— 基址 0x%08X 的布局不是 stride 0x10 + FFFFFFFF 结尾",
                      nRead, kMaxSlots, (unsigned)base);
        reason = b2;
        // v0.9.37：把基址处前 8 组的 4 个 DWORD 打出来，用真实内存反推 stride 与 X/Y 偏移。
        for (int g = 0; g < 8; ++g) {
            const std::uint32_t pg = base + (std::uint32_t)g * kStride;
            std::uint32_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
            if (!SafeRead32(pg, &w0) || !SafeRead32(pg + 4u, &w1) ||
                !SafeRead32(pg + 8u, &w2) || !SafeRead32(pg + 0x0Cu, &w3)) break;
            char gb[300];
            std::snprintf(gb, sizeof(gb),
                          "slot %d: 0x%08X = %08X %08X %08X %08X | 按 +0x0C 高字节 = (%d,%d)",
                          g, (unsigned)pg, (unsigned)w0, (unsigned)w1, (unsigned)w2, (unsigned)w3,
                          (int)((w3 >> 8) & 0xFFu), (int)((w3 >> 24) & 0xFFu));
            RawLog(gb);
        }
        DumpHex("tbl-dump", dumpBase, 256);
        return false;
    }
    // v0.9.44：组数超过槽位上限（默认 256）就说明这不是箱表 —— 实测 0x0087F940 是线程栈，
    // 能一路读到 4096 组「合法坐标」。每拍构造这么大的 vector 会把进程堆搅得很碎，
    // 而 MCV 展开成基地需要一次分配大量对象，正好在这种碎片堆上崩。
    const int slotLimit = (g_cfg.crateSlots > 0) ? g_cfg.crateSlots : 256;
    if ((int)out.size() > slotLimit) {
        const int n = (int)out.size();
        out.clear();
        char b2[300];
        std::snprintf(b2, sizeof(b2), "读到 %d 组 > 槽位上限 %d —— 不是箱表（基址 0x%08X）",
                      n, slotLimit, (unsigned)base);
        reason = b2;
        return false;
    }
    char b[460];    // v0.9.40：v0.9.37 把这个声明挪进了 if 块并改名 b2，成功分支只剩使用、
                    // 没有声明，CI 直接报 C2065: 'b' undeclared identifier（1443/1446 行）
    std::snprintf(b, sizeof(b),
                  "脚本布局 stride=0x10 X@+0x00 Y@+0x01 | 基址 0x%08X | 有效 %d 组 | 终止于第 %d 组(0x%08X FFFFFFFF)",
                  (unsigned)base, (int)out.size(), termIdx, (unsigned)termAddr);
    reason = b;
    // v0.9.38：读通了也要打全组原始字节。实测 61 组里只有 3 个是真箱子，
    // 其余是坐标恰好合法的空槽 —— 只看解析后的坐标分不出来，必须看 +0x00/+0x04/+0x08。
    {
        const int gShow = (int)out.size() > 96 ? 96 : (int)out.size();
        for (int i = 0; i < gShow; ++i) {
            const std::uint32_t p = out[i].addr;
            std::uint32_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
            if (!SafeRead32(p, &w0) || !SafeRead32(p + 4u, &w1) ||
                !SafeRead32(p + 8u, &w2) || !SafeRead32(p + 0x0Cu, &w3)) break;
            char gb[300];
            std::snprintf(gb, sizeof(gb),
                          "slot %d: 0x%08X = %08X %08X %08X %08X | (%d,%d)",
                          i, (unsigned)p, (unsigned)w0, (unsigned)w1, (unsigned)w2, (unsigned)w3,
                          (int)((w3 >> 8) & 0xFFu), (int)((w3 >> 24) & 0xFFu));
            RawLog(gb);
        }
        if ((int)out.size() > gShow) {
            char rb[200];
            std::snprintf(rb, sizeof(rb), "slot: 共 %d 组，只打前 %d 组", (int)out.size(), gShow);
            RawLog(rb);
        }
    }
    // v0.9.39：不管坐标合不合法，基址起 256 字节（16 组）原样落地。
    // slot 行是按 out 打的、会被坐标过滤漏掉几组，这一份不会。
    // v0.9.44：节流到每 10 次打一次 —— 每拍都打 16 行，日志和 IO 都吃不消。
    {
        static int s_dumpTick = 0;
        if (++s_dumpTick >= 10 || s_dumpTick == 1) {
            if (s_dumpTick >= 10) s_dumpTick = 0;
            DumpHex("tbl-dump", dumpBase, 256);
        }
    }
    return true;
}

// ============================================================
// v0.9.33：按「表尾结构」反查箱表基址。
// 用户 CE 脚本给出的布局：每组 0x10 字节，组内 +0x0C=X、+0x0E=Y（各 1 字节），
// 数组以 FFFFFFFF 结尾。所以「一个 FFFFFFFF + 它前面 N 组连续的合法坐标」
// 就是一块箱表；反向 DWORD 由 0x10 步长回推即可得到槽 0 的地址。
// 这条路径不依赖任何模块基址 —— 壳把数据解密到匿名内存也能找到。
// ============================================================
static int g_findTableStage = 0;   // 0=没跑过 1=已跑过（FindCrateTableByTerminator 内部用）
// v0.9.41：反查出的最优候选先放这里，不再直接写 g_cfg.calibrateBase。
// v0.9.40 的日志证明「先写全局、再试读」会把 tbl-dump 打到候选地址上，
// 而且 beat 读箱表也会瞬间切到候选，噪声很大。
static std::uint32_t g_findBest = 0;
// v0.9.36：反查轮次制。每 20 秒一轮、每轮扫完都要试读；读不通就还原基址等下一轮。
static int g_findRound = 0;        // 已跑过的轮数
static bool g_findAdopted = false; // 是否已有一轮试读通过（通过后不再扫）
static DWORD s_findLastScan = 0;   // 上一轮扫描时刻（节流用）
static DWORD s_findDeadline = 0;   // 反查总超时（首轮时刻 + find_wait_sec）

// v0.9.35：autoAdopt=1 时，找到候选就把「连续组数最多」的那个写回 g_cfg.calibrateBase
// （只改本次运行的内存值，不动 ini），供调用方紧接着重试读取。
static void FindCrateTableByTerminator(int autoAdopt) {
    RawLog("find: 开始按「结尾 FFFFFFFF + 组距 0x10 + 组内 +0x0C/+0x0E」反查箱表");
    static unsigned char buf[0x100000];
    const std::uint32_t kTerm = 0xFFFFFFFFu;
    const int kStride = 0x10;
    const int kMinRun = 2;              // 至少 2 组合法坐标才认（只有 1 个箱子时改小这里）
    const int kMaxBack = 256;           // 最多往回数 256 组
    std::uint32_t cand[12];
    int candRun[12];
    int candCnt = 0;
    long hits = 0;                      // FFFFFFFF 命中总数（含被否决的）
    const DWORD t0 = GetTickCount();

    std::uintptr_t addr = 0x00010000;
    while (addr < 0x7FFF0000) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) != sizeof(mbi)) break;
        const std::uintptr_t rb = (std::uintptr_t)mbi.BaseAddress;
        const std::uintptr_t rs = (std::uintptr_t)mbi.RegionSize;
        if (!rs) break;
        const DWORD pr = mbi.Protect;
        const bool readable = (mbi.State == MEM_COMMIT) &&
            (pr & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                   PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
        const std::uintptr_t lim = rb + rs;
        if (readable && rs <= 0x4000000 && !IsSelfModuleAddress((std::uint32_t)rb)) {
            std::uintptr_t q = rb;
            while (q + 4 <= lim) {
                const std::size_t want = (std::size_t)((lim - q) > 0x100000u ? 0x100000u : (lim - q));
                SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)q, buf, want, &got) ||
                    got < (SIZE_T)(kStride * kMinRun + 4)) {
                    q += want ? want : 0x1000;
                    continue;
                }
                for (std::size_t i = 0; i + 4 <= got; i += 4) {
                    std::uint32_t v = 0;
                    std::memcpy(&v, buf + i, 4);
                    if (v != kTerm) continue;
                    ++hits;
                    const std::uint32_t p = (std::uint32_t)(q + i);
                    // 往回数连续合法组
                    int run = 0;
                    for (int k = 1; k <= kMaxBack; ++k) {
                        const std::uint32_t pa = (std::uint32_t)(p - (std::uint32_t)(k * kStride));
                        std::uint32_t w = 0;
                        if (!SafeRead32(pa + 0x0Cu, &w)) break;
                        const int x = (int)(w & 0xFFu);
                        const int y = (int)((w >> 16) & 0xFFu);
                        if (x <= 0 || x >= g_mapW || y <= 0 || y >= g_mapH) break;
                        ++run;
                    }
                    if (run < kMinRun) continue;
                    const std::uint32_t base = (std::uint32_t)(p - (std::uint32_t)(run * kStride));
                    bool dup = false;
                    for (int n = 0; n < candCnt; ++n) if (cand[n] == base) { dup = true; break; }
                    if (dup) continue;
                    if (candCnt < 12) { cand[candCnt] = base; candRun[candCnt] = run; ++candCnt; }
                }
                q += got;
            }
        }
        const std::uintptr_t nx = rb + rs;
        if (nx <= addr) break;
        addr = nx;
    }

    char b[420];
    std::snprintf(b, sizeof(b), "find: 扫描完成，用时 %lu ms，遇到 FFFFFFFF %ld 处，候选 %d 个",
                  (unsigned long)(GetTickCount() - t0), hits, candCnt);
    RawLog(b);
    const int showN = (g_findRound <= 1) ? candCnt : (candCnt > 4 ? 4 : candCnt);  // v0.9.36：后续轮别刷屏
    for (int i = 0; i < showN; ++i) {
        std::uint32_t w = 0;
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        if (SafeRead32(cand[i] + 0x0Cu, &w)) { x1 = (int)(w & 0xFFu); y1 = (int)((w >> 16) & 0xFFu); }
        if (SafeRead32(cand[i] + (std::uint32_t)kStride + 0x0Cu, &w)) {
            x2 = (int)(w & 0xFFu); y2 = (int)((w >> 16) & 0xFFu);
        }
        std::snprintf(b, sizeof(b),
                      "find: #%d 基址=0x%08X 连续 %d 组 首两组=(%d,%d)(%d,%d) → 若真实就填 [map] calibrate_base=0x%08X",
                      i + 1, (unsigned)cand[i], candRun[i], x1, y1, x2, y2, (unsigned)cand[i]);
        RawLog(b);
    }
    if (!candCnt) {
        RawLog("find: 没找到候选 —— 要么这块内存当时没提交（先进对局放箱子再试），"
               "要么真实表里相邻槽不是紧凑排列（那就要靠 CE 给基址）");
        return;
    }
    if (autoAdopt) {
        // 选「连续合法组数最多」的那个；同样组数取先出现的（内存低地址优先）。
        // 不能用 cand[candCnt-1] —— 那是最后一个候选，不等于最优。
        int best = 0;
        for (int i = 1; i < candCnt; ++i)
            if (candRun[i] > candRun[best]) best = i;
        g_findBest = cand[best];
        std::snprintf(b, sizeof(b),
                      "find: 暂定最优候选 0x%08X（连续 %d 组、共 %d 个候选）—— 存到 g_findBest，试读通过才采纳",
                      (unsigned)g_findBest, candRun[best], candCnt);
        RawLog(b);
    }
}

// v0.9.36：反查一轮 → 取最优候选 → 先试读，读通才留。
// 这是对 v0.9.35 的补强：上一版直接采纳候选，而实测在主菜单期扫到的
// 0x000100EC / 0x0009E8A4 这类低地址候选根本不是箱表。
// 判据三条：① 读到终止标记 FFFFFFFF（结构对）② 组数 1~64（一局箱子不会更多）
// ③ 与 [map] crate_count 一致（用户知道地图上放了几个）。任一不符就还原基址、等下一轮。
static bool TryAdoptTableByFind(int round) {
    g_findTableStage = 0;                 // 允许这一轮重扫
    FindCrateTableByTerminator(1);        // 1 = 找到就存到 g_findBest（不碰 g_cfg.calibrateBase）
    char b[760];
    if (!g_findBest) {
        std::snprintf(b, sizeof(b), "find: 第 %d 轮没有候选（箱表多半还没生成）→ 20 秒后再试", round);
        RawLog(b);
        return false;
    }

    const std::uint32_t cand = g_findBest;
    std::vector<Crate> t;
    std::string rs;
    bool ok = ReadCratesByScriptLayout(t, rs, cand);   // 用候选地址试读，不动全局

    if (ok && (t.empty() || (int)t.size() > 64)) {
        std::snprintf(b, sizeof(b),
                      "find: 第 %d 轮候选 0x%08X 读到 %d 组（不在 1~64 的合理范围）→ 丢弃",
                      round, (unsigned)cand, (int)t.size());
        RawLog(b);
        g_findBest = 0;
        return false;
    }
    if (ok && g_cfg.crateCount > 0 && (int)t.size() != g_cfg.crateCount) {
        std::snprintf(b, sizeof(b),
                      "find: 第 %d 轮候选 0x%08X 读到 %d 组 ≠ crate_count=%d → 丢弃"
                      "（地图上实际几个箱子，就把 ini 的 crate_count 改成几）",
                      round, (unsigned)cand, (int)t.size(), g_cfg.crateCount);
        RawLog(b);
        g_findBest = 0;
        return false;
    }
    if (ok) {
        std::snprintf(b, sizeof(b),
                      "find: 第 %d 轮采纳 0x%08X 试读通过（%d 组）→ 就用它继续（只对本次运行生效，不改 ini）",
                      round, (unsigned)cand, (int)t.size());
        RawLog(b);
        g_cfg.calibrateBase = cand;   // 试读通过才真正采纳
        g_findAdopted = true;
        return true;
    }

    std::snprintf(b, sizeof(b),
                  "find: 第 %d 轮候选 0x%08X 试读不通（%s）→ 丢弃，20 秒后再试",
                  round, (unsigned)cand, rs.c_str());
    RawLog(b);
    // v0.9.37：把它读到的坐标打出来 —— 与地图上箱子的实际位置一对照，就知道这候选是真是假。
    const int nShow = (int)t.size() > 32 ? 32 : (int)t.size();
    for (int i = 0; i < nShow; ++i) {
        const Pos q = CellXy(t[i].cell);
        char cb[220];
        std::snprintf(cb, sizeof(cb), "find:   组 %d: 0x%08X cell=%d → (%d,%d)",
                      i, (unsigned)t[i].addr, t[i].cell, q.first, q.second);
        RawLog(cb);
    }
    if (!t.empty()) {
        char nb[220];
        std::snprintf(nb, sizeof(nb), "find:   候选共读到 %d 组（超过 32 组只打前 32 组）", (int)t.size());
        RawLog(nb);
    }
    g_findBest = 0;                       // 丢弃候选；全局基址本来就没被动过
    return false;
}

// v0.9.28：本局（一次「清零 → 重新有值」）是否已标定；箱表归零时由状态机复位。
static bool g_calibDone = false;

static void AutoCalibrateCrateTable(const char* why) {
    if (g_calibDone) return;

    // v0.9.32：布局已由 CE 脚本确定，不再遍历 stride × cell 去猜 ——
    // 直接按「stride 0x10 / X@+0x0C / Y@+0x0E / FFFFFFFF 结尾」读一遍并报结果。
    if (g_cfg.tableLayout == 0) {
        std::vector<Crate> t;
        std::string rs;
        char b[760];
        bool ok = ReadCratesByScriptLayout(t, rs);
        std::snprintf(b, sizeof(b), "calib: 按脚本布局读一遍（stride 0x10, X@+0x0C, Y@+0x0E）→ %s",
                      ok ? "成功" : "失败");
        RawLog(b);
        std::snprintf(b, sizeof(b), "calib: %s", rs.c_str());
        RawLog(b);

        // v0.9.35/36：默认基址读不到时自动全内存反查；v0.9.36 起候选必须先试读通过才留下。
        // 只在 calibrate_base 仍为 0（用户没手工指定）时才自动采纳，不覆盖手工值。
        if (!ok && g_cfg.findTable && g_cfg.calibrateBase == 0) {
            RawLog("calib: 默认基址读不到 → 自动触发全内存反查（候选要先试读，读不通就丢）");
            const int round = g_findRound + 1;
            g_findRound = round;
            s_findLastScan = GetTickCount();
            if (!s_findDeadline) {
                const int ws = g_cfg.findWaitSec > 0 ? g_cfg.findWaitSec : 600;
                s_findDeadline = s_findLastScan + (DWORD)ws * 1000u;
            }
            ok = TryAdoptTableByFind(round);
            if (ok) {
                ok = ReadCratesByScriptLayout(t, rs);   // 基址已切，把坐标带回给下面的逻辑
                std::snprintf(b, sizeof(b), "calib: 已切到 0x%08X 并读通 → %s",
                              (unsigned)g_cfg.calibrateBase, rs.c_str());
                RawLog(b);
            } else {
                RawLog("calib: 反查没有得到可用基址，保持原基址（后续拍会继续重试）");
            }
        }

        g_calibDone = true;                       // 每局只做一次，避免每拍重扫
        if (!ok) {
            std::snprintf(b, sizeof(b), "calib: 本局最终读不到 —— %s", rs.c_str());
            RawLog(b);
            return;
        }
        const int want = g_cfg.crateCount;
        if (want > 0 && (int)t.size() != want) {
            std::snprintf(b, sizeof(b),
                          "calib: 读到 %d 组，与 [map] crate_count=%d 不一致 —— 先确认地图上实际放了几个箱子",
                          (int)t.size(), want);
            RawLog(b);
        } else if (want > 0) {
            std::snprintf(b, sizeof(b),
                          "calib: 读到 %d 组 == crate_count=%d，布局已确认，不必再调 stride/cell",
                          (int)t.size(), want);
            RawLog(b);
        }
        {
            char co[420];
            int n = 0;
            co[0] = '\0';
            for (std::size_t i = 0; i < t.size() && i < 8; ++i) {
                const Pos q = CellXy(t[i].cell);
                n += std::snprintf(co + n, sizeof(co) - (std::size_t)n, " (%d,%d)", q.first, q.second);
            }
            std::snprintf(b, sizeof(b), "calib: 坐标%s", co);
            RawLog(b);
        }
        return;
    }

    const std::uint32_t base = CrateTableBase();   // v0.9.31：ini [map] calibrate_base 可改
    std::uint32_t probe = 0;
    if (!SafeRead32(base, &probe)) {
        char b0[220];
        std::snprintf(b0, sizeof(b0), "calib: 0x%08X 读不到（可能还没进对局），下一拍再试", (unsigned)base);
        RawLog(b0);
        return;                                  // 不置 done，下次再试
    }
    {
        int nz = 0;
        if (ProbeCrateTableBlock(&nz) == 0) {
            RawLog("calib: 箱表当前整块为 00（加载中或箱子还没生成）—— 本次不标定，等箱子出现后再试");
            return;
        }
    }
    g_calibDone = true;
    if (why && *why) {
        char w[220];
        std::snprintf(w, sizeof(w), "calib: 触发时机 —— %s", why);
        RawLog(w);
    }

    // v0.9.26：用户实测「捡到箱子后 +0x4C 与 +0x4E 的数值同步变动」——
    // 捡箱是直接事件证据，这两个相邻 WORD 很可能就是槽内 X/Y。
    // ① cell 候选把 0x4C/0x4E 排最前（旧列表只到 0x2C，根本没试到它们）；
    // ② stride 上限从 0x40 提到 0x60 —— 坐标在 +0x4E 的槽至少 0x50 字节。
    static const int kSt[] = {8, 0x10, 0x14, 0x18, 0x1C, 0x20, 0x24, 0x28, 0x2C, 0x30,
                              0x34, 0x38, 0x3C, 0x40, 0x44, 0x48, 0x4C, 0x50, 0x54, 0x58, 0x5C, 0x60};
    static const int kCo[] = {0x4C, 0x4E, 0x24, 0x26, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20, 0x00};
    const int nSt = (int)(sizeof(kSt) / sizeof(kSt[0]));
    const int nCo = (int)(sizeof(kCo) / sizeof(kCo[0]));
    const int mw = (int)g_mapW, mh = (int)g_mapH;

    char b[520];

    // v0.9.27：不再只留一个「最高分」，而是把所有能读出合法坐标的组合都收集起来。
    // 用户实测：地图上放 3 个宝箱时，+0x4C/+0x4E 恰好只有 3 条有真坐标、其余是 0x000FFF
    // 这类哨兵 —— 于是「有效数 == 已知箱数」成为最强的判据（比单纯取最大分可靠：
    // 取最大分会挑中被噪声灌满的组合）。
    struct CCal { int valid; int dist; int st; int co; };
    static CCal cal[600];
    int cn = 0;

    for (int si = 0; si < nSt; ++si) {
        for (int ci = 0; ci < nCo; ++ci) {
            const int st = kSt[si], co = kCo[ci];
            int valid = 0;
            std::map<int, int> dcnt;
            for (int k = 0; k < 256; ++k) {
                std::uint32_t v = 0;
                const std::uint32_t a = base + (std::uint32_t)(k * st + co);
                if (!SafeRead32(a, &v)) break;
                if (v == 0 || v == 0xFFFFFFFFu) continue;
                const int x = (int)(v & 0xFFFF), y = (int)((v >> 16) & 0xFFFF);
                if (x < 1 || x >= mw || y < 1 || y >= mh) continue;   // 哨兵（如 0x000FFF）在此被排除
                ++valid;
                ++dcnt[(x << 16) | y];
            }
            if (valid > 0 && cn < 600) {
                cal[cn].valid = valid;
                cal[cn].dist = (int)dcnt.size();
                cal[cn].st = st;
                cal[cn].co = co;
                ++cn;
            }
        }
    }
    if (cn == 0) {
        RawLog("calib: 基址 0x0087F940 上没有任何 stride/cell 组合能读出合法坐标 —— "
               "地图上可能还没有宝箱，或这块不是箱表");
        return;
    }

    // 插入排序：① 与已知箱数完全一致 ② 去重数==有效数（无重复，每槽一个真箱子）③ 有效数小的靠前
    const int want = g_cfg.crateCount;
    for (int i = 1; i < cn; ++i) {
        const CCal key = cal[i];
        const bool keyMatch = (want > 0) && (key.valid == want) && (key.dist == want);
        int j = i - 1;
        while (j >= 0) {
            const bool curMatch = (want > 0) && (cal[j].valid == want) && (cal[j].dist == want);
            bool keyFirst;
            if (keyMatch != curMatch) keyFirst = keyMatch;
            else if ((key.dist == key.valid) != (cal[j].dist == cal[j].valid)) keyFirst = (key.dist == key.valid);
            else keyFirst = (key.valid < cal[j].valid);
            if (!keyFirst) break;
            cal[j + 1] = cal[j];
            --j;
        }
        cal[j + 1] = key;
    }

    // 输出前 5 个候选
    for (int i = 0; i < cn && i < 5; ++i) {
        char ex[260];
        ex[0] = '\0';
        int eo = 0, shown = 0;
        for (int k = 0; k < 256 && shown < 4; ++k) {
            std::uint32_t v = 0;
            if (!SafeRead32(base + (std::uint32_t)(k * cal[i].st + cal[i].co), &v)) break;
            if (v == 0 || v == 0xFFFFFFFFu) continue;
            const int x = (int)(v & 0xFFFF), y = (int)((v >> 16) & 0xFFFF);
            if (x < 1 || x >= mw || y < 1 || y >= mh) continue;
            eo += std::snprintf(ex + eo, sizeof(ex) - (size_t)eo, "(%d,%d) ", x, y);
            ++shown;
        }
        const bool match = (want > 0) && (cal[i].valid == want) && (cal[i].dist == want);
        std::snprintf(b, sizeof(b),
                      "calib: #%d stride=0x%X cell=+0x%X 有效=%d 去重=%d%s 例=%s",
                      i + 1, (unsigned)cal[i].st, (unsigned)cal[i].co,
                      cal[i].valid, cal[i].dist, match ? " ★匹配箱数" : "", ex);
        RawLog(b);
    }

    const bool topMatch = (want > 0) && (cal[0].valid == want) && (cal[0].dist == want);
    if (topMatch) {
        // v0.9.31：直接给 calibrate_base（= 槽 0 坐标字段地址），不再混用 map_obj 的语义。
        // 同时给出等价的 map_obj，因为读箱子那条路径仍走 map_obj + crate_off。
        const int cof = (g_cfg.crateOff > 0) ? g_cfg.crateOff : 0x15C;
        std::snprintf(b, sizeof(b),
                      "calib: 建议填 [map] calibrate_base=0x%08X crate_stride=0x%X crate_cell_off=0（crate_off 保持 0x%X）",
                      (unsigned)base, (unsigned)cal[0].st, (unsigned)cof);
        RawLog(b);
        std::snprintf(b, sizeof(b),
                      "calib: 同步把 map_obj 改成 0x%08X（= calibrate_base − crate_off 0x%X），这样读箱子也走对地址",
                      (unsigned)(base - (std::uint32_t)cof), (unsigned)cof);
        RawLog(b);
    } else if (want > 0) {
        std::snprintf(b, sizeof(b),
                      "calib: 没有任何组合的有效数等于 [map] crate_count=%d —— "
                      "若箱子数与地图实际不符，先改正它；否则说明这块不是箱表",
                      want);
        RawLog(b);
    }

}

// ============================================================
// v0.9.28：箱表时机状态机。
// 用户实机观测（2026-12-09）：
//   ① 进游戏前（主菜单）—— 0x0087F940 有值，那是上一局留下的；
//   ② 进入游戏中（加载）—— 数值全部为 00；
//   ③ 进游戏后 —— +0x4C/+0x4E 的值重新生成。
// 结论：只有「本进程内先见到全 0、之后重新出现非 0」之后再标定，读到的才是本局箱子；
// 在①标定会拿到上一局坐标，在②标定必然读到全 0 —— 两种都不该用。
// ============================================================
static int   s_tblPrev = -1;            // 上一拍探针：-1 读不到 / 0 全零 / 1 有值
static bool  s_tblZeroSeen = false;     // 本进程内是否见过全零（= 进过图/加载过）
static DWORD s_tblZeroAt = 0;           // 最近一次「变全零」的时刻
static DWORD s_tblNextTry = 0;          // 下次允许标定的时刻（失败后节流 20 秒）
static int   s_tblRound = 0;            // 清零次数（= 第几局）
static DWORD s_tblStart = 0;            // 首次观测时刻（用于超时提示）
static int   s_tblNonZero = 0;          // 最近一次探针的非零 DWORD 数
static bool  s_tblTimeoutWarned = false;

static void GetCrateTblStatus(int* nz, int* round, int* state) {
    if (nz)    *nz = s_tblNonZero;
    if (round) *round = s_tblRound;
    if (state) *state = s_tblPrev;
}

static void UpdateCrateTableTiming(int beatNo) {
    if (g_cfg.calibMode == 1 || g_cfg.calibMode == 2) return;   // force 走扫描轮；off 完全不标

    int nz = 0;
    const int st = ProbeCrateTableBlock(&nz);
    if (st < 0) {
        // v0.9.30/31：分清三种读不到 —— RESERVE(未提交) / FREE(已释放) / 其它。
        // 只在状态变化时提示一次，否则每 10 秒刷一行没意义。
        s_tblNonZero = nz;
        if (s_tblPrev != st) {
            s_tblPrev = st;
            char nb[300];
            const char* ss = (st == -2) ? "未提交（RESERVE）—— 还在主菜单/加载中，进对局后自动开始"
                            : (st == -3) ? "所在区域已释放（FREE）—— 多半在换图或已退出对局"
                                          : "已提交但读不到（保护位拒绝，或地址无效）";
            std::snprintf(nb, sizeof(nb), "tbl: 箱表 0x%08X %s", (unsigned)CrateTableBase(), ss);
            RawLog(nb);
        }
        return;
    }
    s_tblNonZero = nz;
    const DWORD now = GetTickCount();
    if (!s_tblStart) s_tblStart = now;

    char b[340];

    if (st == 0) {
        if (s_tblPrev != 0) {
            ++s_tblRound;
            g_calibDone = false;            // 新一局：允许重新标定
            s_tblZeroSeen = true;
            s_tblZeroAt = now;
            s_tblNextTry = 0;
            s_tblTimeoutWarned = false;
            std::snprintf(b, sizeof(b),
                          "tbl #%d: 箱表变成全零 → 加载中/未开局，第 %d 次清零，本局标定标记已复位",
                          beatNo, s_tblRound);
            RawLog(b);
        }
        s_tblPrev = 0;
        return;
    }

    const bool firstVal = (s_tblPrev != 1);
    s_tblPrev = 1;

    if (!s_tblZeroSeen) {
        if (firstVal) {
            std::snprintf(b, sizeof(b),
                          "tbl #%d: 箱表有值（非零 DWORD %d），但本次运行还没见过它清零 —— "
                          "按实测这多半是上一局留在主菜单的残留值，不用来标定；进对局（加载会清零）后自动开始",
                          beatNo, nz);
            RawLog(b);
        }
        if (!s_tblTimeoutWarned && s_tblStart &&
            (DWORD)(now - s_tblStart) > (DWORD)(g_cfg.calibWaitSec > 0 ? g_cfg.calibWaitSec : 900) * 1000u) {
            s_tblTimeoutWarned = true;
            RawLog("tbl: 等了很久仍未见到箱表清零。若你的对局加载时本来就不清零，"
                   "把 [map] calibrate_mode 设 1，改回「按扫描拍直接标定」的旧行为");
        }
        return;
    }

    const DWORD waitMs = (DWORD)(g_cfg.calibDelayMs > 0 ? g_cfg.calibDelayMs : 0);
    if (s_tblZeroAt && (now - s_tblZeroAt) < waitMs) return;   // 再等等，让箱子写完
    if (s_tblNextTry && now < s_tblNextTry) return;            // 失败后节流

    std::snprintf(b, sizeof(b),
                  "tbl #%d: 清零后重新出现内容（非零 DWORD %d）→ 本局箱子已生成，开始标定",
                  beatNo, nz);
    RawLog(b);
    AutoCalibrateCrateTable("清零后重新有值（本局首次）");
    if (!g_calibDone) s_tblNextTry = now + 20000;              // 20 秒后再试，别每拍跑 6.8 万次读
}

static void AnalyzeCrateObjectArray() {
    if (g_hitN < 3) {
        RawLog("obj: 格坐标命中太少（<3），无法反推对象数组");
        return;
    }

    static std::uint32_t obj[16384];
    int n = 0;
    for (int i = 0; i < g_hitN && n < 16384; ++i) {
        if (g_hitPos[i] >= 0x24u) obj[n++] = g_hitPos[i] - 0x24u;
    }
    if (n < 3) {
        RawLog("obj: 去掉 0x24 后候选对象不足（<3）");
        return;
    }
    std::sort(obj, obj + n);

    std::map<std::uint32_t, int> diffs;
    for (int i = 1; i < n; ++i) {
        const std::uint32_t d = obj[i] - obj[i - 1];
        if (d >= 0x28u && d <= 0x400u) ++diffs[d];      // 对象至少含 +0x28 的字段
    }
    if (diffs.empty()) {
        RawLog("obj: 候选地址间没有 0x28~0x400 的等差，可能不是紧凑对象数组");
        return;
    }

    std::vector<std::pair<int, std::uint32_t> > top;
    for (std::map<std::uint32_t, int>::iterator it = diffs.begin(); it != diffs.end(); ++it) {
        top.push_back(std::make_pair(it->second, it->first));
    }
    std::sort(top.begin(), top.end());

    char b[400];
    int shown = 0;
    for (int k = (int)top.size() - 1; k >= 0 && shown < 3; --k) {
        const std::uint32_t sd = top[(std::size_t)k].second;
        const int cnt = top[(std::size_t)k].first;

        int bestLen = 0;
        std::uint32_t bestStart = 0;
        int i = 0;
        while (i < n) {
            int len = 1, j = i;
            while (j + 1 < n && obj[j + 1] - obj[j] == sd) { ++len; ++j; }
            if (len > bestLen) { bestLen = len; bestStart = obj[i]; }
            i = j + 1;
        }
        if (bestLen < 3) continue;                       // 至少 3 个连续才像数组

        std::snprintf(b, sizeof(b),
                      "obj: stride=0x%X 等差对=%d 最长链=%d base=0x%08X "
                      "→ [map] map_obj=0x%08X crate_stride=0x%X crate_off=0x24 crate_cell_off=0",
                      (unsigned)sd, cnt, bestLen, (unsigned)bestStart,
                      (unsigned)bestStart, (unsigned)sd);
        RawLog(b);

        char ex[220];
        ex[0] = '\0';
        int eo = 0, sn2 = 0;
        for (int q = 0; q < bestLen && sn2 < 4; ++q) {
            std::uint32_t v = 0;
            SIZE_T g = 0;
            const std::uint32_t a = bestStart + (std::uint32_t)q * sd + 0x24u;
            if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)a, &v, 4, &g) || g != 4) break;
            const int x = (int)(v & 0xFFFF), y = (int)((v >> 16) & 0xFFFF);
            eo += std::snprintf(ex + eo, sizeof(ex) - (size_t)eo, "(%d,%d) ", x, y);
            ++sn2;
        }
        std::snprintf(b, sizeof(b), "obj: base 起前 %d 个候选坐标 %s", sn2, ex);
        RawLog(b);
        ++shown;
    }
    if (shown == 0) {
        RawLog("obj: 没有找到 3 个以上等差的候选对象；请在 CE 里看断点时的 ESI 附近"
               "（如 ESI-0x100 ~ ESI+0x100）是否还有同类对象，并记下它到下一个的间隔");
    }
}

static int LogCrateCandidates() {
    XrefCrateFormatString();   // v0.9.15：字符串反查（只跑一次，v0.9.22 已去掉 NUL 要求）
    ScanCrateCodePatterns();   // v0.9.22：直接搜箱子遍历代码的 8 字节特征（主力方案）
    ScanRegionsForHits();
    AnalyzeCrateObjectArray();   // v0.9.24：命中地址 -0x24 反推对象数组 base/stride
    if (g_cfg.calibMode == 1)
        AutoCalibrateCrateTable("force 模式：扫描轮内直接标定");   // v0.9.28：auto 模式改由箱表状态机触发
    int okCount = 0;
    char buf[420];
    std::snprintf(buf, sizeof(buf), "scan: 扫到 %d 个「像格坐标」的 DWORD，开始按 stride 聚类", g_hitN);
    RawLog(buf);
    if (g_hitN < 2) { RawLog("scan: 命中太少，无法聚类（地图上可能确实没有宝箱）"); return okCount; }

    const int strides[2] = {0x14, 0x10};
    for (int si = 0; si < 2; ++si) {
        const int st = strides[si];
        std::map<std::uint32_t, int> vote;
        for (int i = 0; i < g_hitN; ++i) {
            for (int k = 0; k < 256; ++k) {
                const std::uint32_t base = g_hitPos[i] - 8u - (std::uint32_t)(k * st);
                if (base < 0x10000) continue;
                ++vote[base];
            }
        }
        // 取支持数最高的 4 个
        for (int pick = 0; pick < 4; ++pick) {
            std::uint32_t bestBase = 0;
            int bestVote = 0;
            for (std::map<std::uint32_t, int>::iterator it = vote.begin(); it != vote.end(); ++it) {
                if (it->second > bestVote) { bestVote = it->second; bestBase = it->first; }
            }
            if (bestVote < 2 || !bestBase) break;
            vote.erase(bestBase);

            // v0.9.14：读满 256 槽并做「结构验证」——真实箱子表绝大部分槽是空的。
            int empty = 0, valid = 0, shown = 0;
            std::map<int, int> dcnt;
            char ex[240];
            ex[0] = '\0';
            int eo = 0;
            for (int k = 0; k < 256; ++k) {
                std::uint32_t v = 0;
                SIZE_T g = 0;
                const std::uint32_t pa = bestBase + (std::uint32_t)(k * st) + 8u;
                if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)pa, &v, 4, &g) || g != 4) break;
                if (v == 0 || v == 0xFFFFFFFFu) { ++empty; continue; }
                const int x = (int)(v & 0xFFFF), y = (int)((v >> 16) & 0xFFFF);
                if (x <= 0 || x >= g_mapW || y <= 0 || y >= g_mapH) continue;
                if (LooksLikeAsciiText(v)) continue;
                ++valid;
                ++dcnt[XyCell(x, y)];
                if (shown < 4 && eo < (int)sizeof(ex) - 24) {
                    eo += std::snprintf(ex + eo, sizeof(ex) - (size_t)eo, "(%d,%d) ", x, y);
                    ++shown;
                }
            }
            if (empty < 200 || valid < 1) {
                // 结构不符：不是箱子表（绝大多数是文本区或普通数组），静默跳过
                continue;
            }
            std::snprintf(buf, sizeof(buf),
                          "scan: 候选 stride=0x%X base=0x%08X 支持=%d 空%d 有效%d 去重%d 例=%s"
                          "→ 若与游戏里箱子一致，把 [map] map_obj 填 0x%08X（= base-0x15C）",
                          st, (unsigned)bestBase, bestVote, empty, valid, (int)dcnt.size(), ex,
                          (unsigned)(bestBase - 0x15Cu));
            RawLog(buf);
            ++okCount;
        }
    }
    std::snprintf(buf, sizeof(buf),
                  "scan: 完成。结构合格的候选 %d 个。对照游戏里宝箱的实际格子挑一个 base；"
                  "地图上最好先放 1~2 个箱子再扫。", okCount);
    RawLog(buf);
    return okCount;
}

static bool ReadCratesFromMap(std::vector<Crate>& out, std::string& reason) {
    if (!g_cfg.mapObj || g_cfg.crateStride <= 0 || g_cfg.crateSlots <= 0) {
        reason = "map_obj 未配置";
        return false;
    }

    // v0.6.0（建议 3）：只用一个基底。map_obj 的 vtable 字段被当成第二个 base 只会引入误报；
    // 确实是指针槽时用 map_obj_is_ptr=1 显式切换。
    // v0.8.4：map_obj 是 exe 映像内的静态槽，按 rebase 换算后再读
    std::uint32_t base = Reb(g_cfg.mapObj);
    if (g_cfg.mapObjIsPtr) {
        std::uint32_t ptr = 0;
        if (!SafeRead32(Reb(g_cfg.mapObj), &ptr) || !ptr) {
            reason = "map_obj 指针槽不可读";
            return false;
        }
        base = ptr;
    }

    // v0.9.5：候选改成一整组 (偏移, 步长, 格内偏移)。
    // 只换偏移、不动 stride/cell，正是之前一直读不到箱子的直接原因 ——
    // 实机数据显示 0x15C 与 0x170 相差 0x14，格坐标落在槽内 +0x08（0082008A → x=130,y=138）。
    std::vector<int> cOff, cStride, cCell;
    if (!g_cfg.comboOff.empty()) {
        cOff = g_cfg.comboOff;
        cStride = g_cfg.comboStride;
        cCell = g_cfg.comboCell;
    } else {
        std::vector<int> offs = g_cfg.crateOffCands;
        if (offs.empty()) offs.push_back(g_cfg.crateOff);
        for (std::size_t i = 0; i < offs.size(); ++i) {
            cOff.push_back(offs[i]);
            cStride.push_back(g_cfg.crateStride);
            cCell.push_back(g_cfg.crateCellOff);
        }
    }

    // 稳态快速路：已确认的组合先单读一次（每 tick 只读 crate_slots 个槽）
    static std::uint32_t s_bestBase = 0;
    static int s_bestOff = 0, s_bestStride = 0, s_bestCell = 0;
    if (s_bestBase && s_bestOff && s_bestStride) {
        MapPick p;
        std::vector<Crate> t;
        if (ScanMapAtV(s_bestBase, s_bestOff, s_bestStride, s_bestCell, t, p)) {
            out.swap(t);
            reason = "MapClass 槽位(缓存)";
            return true;
        }
        s_bestBase = 0;
        s_bestOff = 0;
    }

    // 全量打分：逐组试，选「去重数最多、重复最少」的那组
    MapPick best;
    std::vector<Crate> bestOut;
    std::string table;
    for (std::size_t gi = 0; gi < cOff.size(); ++gi) {
        MapPick p;
        std::vector<Crate> t;
        const int st = (gi < cStride.size()) ? cStride[gi] : g_cfg.crateStride;
        const int ce = (gi < cCell.size()) ? cCell[gi] : g_cfg.crateCellOff;
        ScanMapAtV(base, cOff[gi], st, ce, t, p);
        char line[160];
        std::snprintf(line, sizeof(line), "0x%X/%d/+%d 有效%d 去重%d 重复%d",
                      (unsigned)cOff[gi], st, ce, p.valid, p.uniq, p.dup);
        if (!table.empty()) table += " | ";
        table += line;
        if (p.score > best.score) {
            best = p;
            bestOut.swap(t);
        }
    }

    if (best.score <= 0) {
        char rb[600];
        std::snprintf(rb, sizeof(rb), "MapClass 槽位全空（试了 %d 组：%s）",
                      (int)cOff.size(), table.c_str());
        reason = rb;
        return false;
    }

    // v0.9.5：缓存整组三元组，下一拍直接走快路
    s_bestBase = best.base;
    s_bestOff = best.off;
    s_bestStride = best.stride;
    s_bestCell = best.cellOff;

    // v0.6.0（建议 2）：随机数据也可能凑出「有效格」，所以要求连续两拍结果一致才缓存。
    static std::uint32_t s_pendBase = 0;
    static int s_pendOff = 0;
    static int s_pendN = -1;
    const bool confirmed = (best.base == s_pendBase && best.off == s_pendOff && best.uniq == s_pendN);

    // 日志：候选结果或箱数变化时写一行，带前 3 个坐标方便肉眼核对
    static std::uint32_t s_lastBase = 0;
    static int s_lastOff = 0;
    static int s_lastN = -1;
    if (best.base != s_lastBase || best.off != s_lastOff || best.uniq != s_lastN) {
        char coord[180];
        int co = 0;
        coord[0] = '\0';
        for (size_t i = 0; i < bestOut.size() && i < 3; ++i) {
            const Pos q = CellXy(bestOut[i].cell);
            co += std::snprintf(coord + co, sizeof(coord) - (size_t)co, " (%d,%d)", q.first, q.second);
        }
        Log("map: base=%08X off=0x%X 箱数=%d%s | 候选 %s |%s",
            best.base, (unsigned)best.off, best.uniq,
            confirmed ? "（两拍一致，已缓存）" : "（待下一拍确认）", table.c_str(), coord);
        s_lastBase = best.base;
        s_lastOff = best.off;
        s_lastN = best.uniq;
    }

    out.swap(bestOut);
    if (confirmed) {
        s_bestBase = best.base;
        s_bestOff = best.off;
        reason = "MapClass 槽位";
    } else {
        s_pendBase = best.base;
        s_pendOff = best.off;
        s_pendN = best.uniq;
        reason = "MapClass 槽位(待确认)";
    }
    return true;
}

// v0.9.45：按 CE 反汇编实证的「指针数组」读箱表 —— 这是真正的结构。
// 依据（用户 CE 截图，gamemd.exe+1117D5 起的箱子遍历函数）：
//     A1 A83CA800   mov eax,[0x00A83CA8]    ; 数量 = [模块基址 + 0x683CA8]
//     A1 9C3CA800   mov eax,[0x00A83C9C]    ; 数组基址 = [模块基址 + 0x683C9C]
//     8B 34 98      mov esi,[eax+ebx*4]     ; 元素 4 字节，是指向箱子对象的指针
//     8D 56 24      lea edx,[esi+24]        ; 对象 +0x24 处（与历史断点的 X@+0x24 吻合）
//     8D 4E 64      lea ecx,[esi+64]        ; 对象 +0x64 处（另一个待识别字段）
// 与 0x0087F940 完全不是一回事 —— 那个是线程栈，这个才是数组。基址照样用模块名取，
// 不写死绝对地址；0x683C9C / 0x683CA8 只是 exe 内部的 RVA。
static bool ReadCratesByPointerArray(std::vector<Crate>& out, std::string& reason) {
    out.clear();
    const std::uint32_t mod = ModuleBaseByName("gamemd.exe");
    char b[320];
    if (!mod) { reason = "gamemd.exe 基址取不到"; return false; }
    const std::uint32_t arrBase = mod + 0x683C9Cu;
    const std::uint32_t cntAddr = mod + 0x683CA8u;

    std::uint32_t cnt = 0;
    if (!SafeRead32(cntAddr, &cnt)) {
        std::snprintf(b, sizeof(b), "数量读不到（0x%08X）—— 该页可能未提交", (unsigned)cntAddr);
        reason = b;
        return false;
    }
    if (cnt == 0) { reason = "数量为 0（箱子还没生成，或不在对局内）"; return false; }
    if (cnt > 4096) {
        std::snprintf(b, sizeof(b), "数量异常 %u（>4096）—— 地址可能不对", (unsigned)cnt);
        reason = b;
        return false;
    }
    std::uint32_t arr = 0;
    if (!SafeRead32(arrBase, &arr) || !arr) {
        std::snprintf(b, sizeof(b), "数组基址读不到（0x%08X，值为 0x%08X）",
                      (unsigned)arrBase, (unsigned)arr);
        reason = b;
        return false;
    }

    int bad = 0;
    // v0.9.46：候选 dump。数量字段不一定等于箱数，数组里可能混着别的对象 —— 把每项的
    // 指针、+0x24/+0x26 原始值、解析坐标、+0x64 全打出来，靠坐标是否落在合理范围分辨。
    // 节流：每 20 次读取打一轮，避免每拍刷屏（[map] dump_candidates=0 可关）。
    static volatile LONG s_dumpKick = 0;
    const bool wantDump = (g_cfg.dumpCandidates > 0) &&
                          (((InterlockedIncrement(&s_dumpKick)) % 20) == 0);
    for (std::uint32_t i = 0; i < cnt && i < 4096u; ++i) {
        std::uint32_t p = 0;
        if (!SafeRead32(arr + i * 4u, &p) || !p) {
            ++bad;
            if (wantDump) {
                char d[128];
                std::snprintf(d, sizeof(d), "cand[%u] 指针读失败 槽=0x%08X 值=0x%08X",
                              (unsigned)i, (unsigned)(arr + i * 4u), (unsigned)p);
                RawLog(d);
            }
            continue;
        }
        std::uint32_t xw = 0, yw = 0;
        if (!SafeRead32(p + 0x24u, &xw) || !SafeRead32(p + 0x26u, &yw)) {
            ++bad;
            if (wantDump) {
                char d[140];
                std::snprintf(d, sizeof(d), "cand[%u] 坐标读失败 p=0x%08X +24=0x%08X +26=0x%08X",
                              (unsigned)i, (unsigned)p, (unsigned)xw, (unsigned)yw);
                RawLog(d);
            }
            continue;
        }
        int x = (int)(xw & 0xFFFFu);
        int y = (int)(yw & 0xFFFFu);
        if (!ValidXy(Pos(x, y))) {
            // 兼容「movsx 按单字节读」的形态：+0x24 低字节 = X，+0x26 低字节 = Y
            const int xb = (int)(xw & 0xFFu);
            const int yb = (int)(yw & 0xFFu);
            if (ValidXy(Pos(xb, yb))) { x = xb; y = yb; }
            else { ++bad; continue; }
        }
        if (wantDump) {
            std::uint32_t w64 = 0;
            SafeRead32(p + 0x64u, &w64);
            char d[160];
            std::snprintf(d, sizeof(d), "cand[%u] p=0x%08X +24=0x%08X -> (%d,%d) +64=0x%08X",
                          (unsigned)i, (unsigned)p, (unsigned)xw, x, y, (unsigned)w64);
            RawLog(d);
        }
        Crate c;
        c.addr = p;
        c.cell = XyCell(x, y);
        out.push_back(c);
    }

    std::snprintf(b, sizeof(b),
                  "指针数组 基址 0x%08X（数量字段 0x%08X=%u）| 读成 %d 个、跳过 %d 个",
                  (unsigned)arr, (unsigned)cntAddr, (unsigned)cnt, (int)out.size(), bad);
    reason = b;
    return true;
}

// v0.9.47：不管 table_layout 走哪条路，都节流落一份「模块基址 + 0x47F940」的原始字节。
static void DumpTableProbe() {
    if (!g_cfg.dumpTable) return;
    static volatile LONG s_kick = 0;
    const LONG k = InterlockedIncrement(&s_kick);
    if (k != 1 && (k % 20) != 0) return;
    const std::uint32_t b = CrateTableScriptBase();
    if (!b) return;
    DumpHex("tbl-probe", b, 256);
}

static bool ReadCrates(std::vector<Crate>& out, std::string& reason) {
    out.clear();
    DumpTableProbe();   // v0.9.47：先落一份 0x47F940 原始字节，再按布局读箱
    // v0.9.32：默认走 CE 脚本验证过的真实布局。老路径（MapClass 猜偏移）会把随机内存
    // 当箱子（历史日志里的 (1,0) 就是这么来的），所以失败时不再回退，只如实报原因。
    if (g_cfg.tableLayout == 2) {
        return ReadCratesByPointerArray(out, reason);
    }
    if (g_cfg.tableLayout == 0) {
        return ReadCratesByScriptLayout(out, reason);
    }
    // v0.6.0（建议 5）：旧链式读法（base=0x0087F940 → next 链）整段删除。
    return ReadCratesFromMap(out, reason);
}

// ============================================================
// 距离与巡逻
// ============================================================

static double Dist(Pos a, Pos b, Metric m) {
    int dx = std::abs(a.first - b.first);
    int dy = std::abs(a.second - b.second);
    if (m == kManhattan) return (double)(dx + dy);
    if (m == kEuclid) return std::sqrt((double)(dx * dx + dy * dy));
    return (double)(dx > dy ? dx : dy);
}

static const std::map<std::string, Pos>& Dirs() {
    static const std::map<std::string, Pos> d = {
        {"n", {0, -1}},  {"s", {0, 1}},    {"e", {1, 0}},   {"w", {-1, 0}},
        {"ne", {1, -1}}, {"nw", {-1, -1}}, {"se", {1, 1}},  {"sw", {-1, 1}},
    };
    return d;
}

static std::string DirName(Pos d) {
    for (const auto& kv : Dirs())
        if (kv.second == d) return kv.first;
    return "?";
}

static Pos PickPatrolDir(const std::string& cfgDir, const Pos* lastDir, bool avoidBack) {
    auto it = Dirs().find(cfgDir);
    if (it != Dirs().end()) return it->second;
    std::vector<Pos> names;
    for (const auto& kv : Dirs()) names.push_back(kv.second);
    if (avoidBack && lastDir) {
        std::vector<Pos> filtered;
        for (const Pos& p : names)
            if (p != Pos(-lastDir->first, -lastDir->second)) filtered.push_back(p);
        if (!filtered.empty()) names = filtered;
    }
    return names[(size_t)(std::rand() % (int)names.size())];
}

static bool PatrolTarget(Pos pos, Pos dir, int steps, Pos& out, Pos& outDir) {
    Pos cur = dir;
    for (int t = 0; t < 8; ++t) {
        int sx = pos.first + cur.first * steps;
        int sy = pos.second + cur.second * steps;
        if (sx < 0) sx = 0;
        if (sx > g_mapW - 1) sx = g_mapW - 1;
        if (sy < 0) sy = 0;
        if (sy > g_mapH - 1) sy = g_mapH - 1;
        if (sx != pos.first || sy != pos.second) {
            out = Pos(sx, sy);
            outDir = cur;
            return true;
        }
        cur = PickPatrolDir("random", nullptr, false);
    }
    return false;
}

// ============================================================
// v0.4.0：游戏内命令驱动（鼠标右键点击 + 警戒键），全程不写游戏内存
//
// 【v0.5.1 已整段移除】v0.4.0 那套「模拟鼠标右键点击」的实现全部删掉了 ——
// 用户要求任何环节都不模拟鼠标。下发只剩「写内存字段 dest_off / mission_off」一条路，
// 见下面的 SendMove。
// ============================================================

// （此处原本是键盘/鼠标注入辅助函数，v0.5.1 已整段删除）

// ============================================================
// 下发移动（v0.6.0）：调 UnitClass::MoveTo 虚函数，坐标是 CoordStruct
//
// 为什么不再写字段（P0-1）：Destination 在对象里是 CoordStruct*，不是格索引。
// 把 y*W+x 写进指针字段，引擎下一秒就会把它当地址解引用 → 要么不动，要么直接 IE。
// MoveTo 是 GrizzlyCrateBot 验证过的路径：vtable + 0x4FC，参数 CoordStruct*。
// write=false 时只看不动。
// ============================================================

struct CoordXYZ {
    int X;
    int Y;
    int Z;
};
using MoveToFn = bool(__thiscall*)(void*, CoordXYZ*);

static bool SendMove(Pos xy) {
    if (!g_cfg.write) return false;
    // v0.9.17：MoveTo 是引擎虚函数，只能在 hook 回调（游戏主线程）里调。
    // 之前 worker 线程也会走到这里（StepIfDue 线程驱动），从非主线程改 UnitClass
    // 状态机极易 IE。线程驱动时只记一行、不下发。
    if (InterlockedCompareExchange(&g_lastDriver, 0, 0) == 1) {
        static volatile LONG s_thrMoveKick = 0;
        BeatOnce(&s_thrMoveKick, "move: 当前由 worker 线程驱动，不发移动指令（等主线程 hook 下发）");
        return false;
    }
    const std::uint32_t t = ActiveTankAddr();
    if (!t || !g_cfg.execVtOff) return false;

    static volatile LONG s_vtKick = 0;    // vtable / 函数指针读不到时只提示一次
    static volatile LONG s_callKick = 0;  // 首次真正调用 MoveTo 时记一行

    std::uint32_t vt = 0;
    if (!SafeRead32(t, &vt) || !vt) {
        BeatOnce(&s_vtKick, "move: 单位 %08X 的 vtable 读不到（对象地址可能不对）", t);
        return false;
    }
    std::uint32_t fn = 0;
    if (!SafeRead32(vt + (std::uint32_t)g_cfg.execVtOff, &fn) || !fn) {
        BeatOnce(&s_vtKick, "move: vtable %08X + 0x%X 读不到函数（moveto_vt_off 需标定）",
                 vt, (unsigned)g_cfg.execVtOff);
        return false;
    }

    // 格 → lepton：每格 256，取格心 +128（与 GrizzlyCrateBot 一致）
    CoordXYZ crd;
    crd.X = (xy.first << 8) + 128;
    crd.Y = (xy.second << 8) + 128;
    crd.Z = 0;   // 未取 CellClass 高度，按地面 0 处理
    const bool ok = ((MoveToFn)(std::uintptr_t)fn)((void*)(std::uintptr_t)t, &crd);
    BeatOnce(&s_callKick, "move: 首次 MoveTo(target=%08X cell=%d,%d via %08X) → %s",
             t, xy.first, xy.second, fn, ok ? "true" : "false");
    return ok;
}

// ============================================================
// 状态与步进
// ============================================================

struct TargetState {
    bool active = false;
    std::uint32_t addr = 0;
    Pos xy{0, 0};
    DWORD started = 0;
    DWORD lastIssue = 0;
};

struct PatrolState {
    bool active = false;
    Pos xy{0, 0};
    DWORD started = 0;
    DWORD eta = 0;
    DWORD lastIssue = 0;
};

struct BotState {
    TargetState target;
    PatrolState patrol;
    std::map<std::uint32_t, DWORD> blacklist;
    Pos lastPos{20, 20};
    bool hasLastDir = false;
    Pos lastDir{0, 0};
    int picked = 0, timeouts = 0, issued = 0, patrols = 0;
};

static BotState g_bot;

// v0.8.0（按 v29 的做法）：不填任何地址也能知道「哪些坦克被框选/被下命令」。
// 原理：框选后引擎会给这批单位逐个走 Mission_Enter，钩子每次都能拿到 ESI = 单位对象。
// 所以只要记录「最近出现过哪些单位地址」，就等于拿到了被选中目标的清单 ——
// 不需要 [tank] addr，也不需要 MapClass/UnitClass 的静态地址。
static std::map<std::uint32_t, DWORD> g_seenUnits;   // 单位地址 → 最后出现 tick

// v0.9.17：g_seenUnits 被两个线程同时访问 ——
//   写：NoteUnitSeen 由 hook 回调（游戏主线程）调用；
//   读/删：StepIfDue 每拍遍历并 erase（worker 线程）。
// std::map 不是线程安全的，一边 insert 一边 erase 会破坏红黑树结构（漏单位甚至崩）。
// 配一把 CRITICAL_SECTION，懒初始化（谁先到谁建），持有时间只覆盖 map 操作本身。
static CRITICAL_SECTION g_seenCs;
static volatile LONG g_seenCsReady = 0;   // 0=未建 1=正在建 2=可用

static void SeenEnsure() {
    if (InterlockedCompareExchange(&g_seenCsReady, 1, 0) == 0) {
        InitializeCriticalSection(&g_seenCs);
        InterlockedExchange(&g_seenCsReady, 2);
        return;
    }
    while (InterlockedCompareExchange(&g_seenCsReady, 0, 0) != 2) Sleep(0);
}
static void SeenLock()   { SeenEnsure(); EnterCriticalSection(&g_seenCs); }
static void SeenUnlock() { LeaveCriticalSection(&g_seenCs); }

static void NoteUnitSeen(std::uint32_t self) {
    if (!self) return;
    SeenLock();
    g_seenUnits[self] = GetTickCount();
    SeenUnlock();
}

static bool ReadTankPos(Pos& out) {
    const std::uint32_t addr = ActiveTankAddr();
    if (!addr) return false;
    // v0.9.53：先读 +0x558 的打包格坐标（高 16 = X、低 16 = Y）—— 这个直接就是格，
    // 不用 lepton 换算，也是 TechReader 里真正在用的那一组。
    if (g_cfg.cellOff > 0) {
        std::uint32_t packed = 0;
        if (SafeRead32(addr + (std::uint32_t)g_cfg.cellOff, &packed) && packed) {
            const Pos pc((int)((packed >> 16) & 0xFFFFu), (int)(packed & 0xFFFFu));
            if (ValidXy(pc)) { out = pc; return true; }
        }
    }
    // 退回 lepton：+0xA0 = X、+0x9C = Y（1 格 = 256）
    std::uint32_t xr = 0, yr = 0;
    if (!SafeRead32(addr + (std::uint32_t)g_cfg.offX, &xr)) return false;
    if (!SafeRead32(addr + (std::uint32_t)g_cfg.offY, &yr)) return false;
    Pos p(LeptonToCell(xr), LeptonToCell(yr));
    if (!ValidXy(p)) return false;
    out = p;
    return true;
}

// v0.9.43：只「读」按键状态，不模拟任何输入（红线：不得模拟鼠标/键盘）。
static void PollIngameHotkey() {
    static bool s_prevDown = false;
    if (!g_cfg.ingameHotkey) return;
    const bool down = (GetAsyncKeyState((int)g_cfg.ingameHotkey) & 0x8000) != 0;
    if (down && !s_prevDown) {
        const bool nowOn = (InterlockedCompareExchange(&g_ingameManual, 0, 0) == 0);
        InterlockedExchange(&g_ingameManual, nowOn ? 1 : 0);
        Log("ingame: 热键 0x%X → 手动标记为%s", (unsigned)g_cfg.ingameHotkey,
            nowOn ? "已在对局中（不再自动判断）" : "未进对局（恢复自动判断）");
    }
    s_prevDown = down;
}

// v0.9.43：判断现在是不是在游戏画面里（而不是主菜单/选图/加载中）。
// 依据按可靠性排序：always 模式 > 热键手动标记 > 坦克位置可读 > hook 回过单位。
// 前两条不受加壳影响；后两条是间接信号（坦克地址未标定时只能靠 hook）。
static bool IsInGameNow(char* why, std::size_t whyLen) {
    if (g_cfg.ingameMode == 2) {
        std::snprintf(why, whyLen, "mode=always，不判断");
        return true;
    }
    if (InterlockedCompareExchange(&g_ingameManual, 0, 0) != 0) {
        std::snprintf(why, whyLen, "热键手动标记");
        return true;
    }
    Pos p{0, 0};
    if (ReadTankPos(p)) {
        std::snprintf(why, whyLen, "坦克位置可读 (%d,%d)", p.first, p.second);
        return true;
    }
    const LONG seen = InterlockedCompareExchange(&g_hookSeen, 0, 0);
    if (seen > 0) {
        std::snprintf(why, whyLen, "hook 回调见过单位 %ld 次", (long)seen);
        return true;
    }
    std::snprintf(why, whyLen, "坦克位置读不到（tank.addr=0）、hook 未见单位、无热键标记");
    return false;
}

// v0.9.53：单位列表诊断（TechReader 实测 0x008B3DC4 = Items 指针、+4 = Count）。
// 每 30 秒打一次，列出 HP / Cell / Mission / 是否选中 —— 用来确认「那辆车在哪」。
static void DumpUnitList() {
    static DWORD s_last = 0;
    const DWORD now = GetTickCount();
    if (s_last && (now - s_last) < 30000) return;
    s_last = now;

    if (!g_cfg.footArray) return;
    std::uint32_t items = 0;
    if (!SafeRead32(g_cfg.footArray, &items)) {
        Log("units: foot_array=0x%08X 读失败（页不可读）", (unsigned)g_cfg.footArray);
        return;
    }
    std::uint32_t cntRaw = 0;
    if (!SafeRead32(g_cfg.footArray + (std::uint32_t)g_cfg.footCountOff, &cntRaw)) return;
    int count = (int)cntRaw;
    if (!items || items < 0x10000 || count <= 0 || count > 4096) {
        Log("units: foot_array=0x%08X items=0x%08X count=%d（未就绪或布局不符）",
            (unsigned)g_cfg.footArray, (unsigned)items, count);
        return;
    }
    if (count > g_cfg.unitListMax) count = g_cfg.unitListMax;

    std::uint32_t sel = 0;
    if (g_cfg.selectAddr) {
        if (!SafeRead32(g_cfg.selectAddr, &sel) || !sel) SafeRead32(Reb(g_cfg.selectAddr), &sel);
    }
    Log("units: items=0x%08X count=%d 选中槽=0x%08X → 0x%08X",
        (unsigned)items, count, (unsigned)g_cfg.selectAddr, (unsigned)sel);

    int valid = 0;
    for (int i = 0; i < count; ++i) {
        std::uint32_t u = 0;
        if (!SafeRead32(items + (std::uint32_t)(i * 4), &u)) continue;
        if (!u || u < 0x10000) continue;
        std::uint32_t hp = 0, packed = 0, mis = 0;
        SafeRead32(u + (std::uint32_t)g_cfg.hpOff, &hp);
        if ((int)hp <= 0 || (int)hp > 200000) continue;
        SafeRead32(u + (std::uint32_t)g_cfg.cellOff, &packed);
        SafeRead32(u + (std::uint32_t)g_cfg.guardOff, &mis);
        ++valid;
        Log("  unit[%02d] 0x%08X HP=%-5d cell=(%d,%d) mission=%d%s",
            i, (unsigned)u, (int)hp,
            (int)((packed >> 16) & 0xFFFFu), (int)(packed & 0xFFFFu), (int)mis,
            (sel && u == sel) ? "  <<< 当前选中" : "");
    }
    Log("units: 有效 %d 个（本次最多列 %d 个）", valid, count);
}

static void Tick() {
    // v0.5.0：只有检测到「警戒」才干活。没警戒就什么都不做 —— 这是用户要求的核心顺序。
    // v0.7.0：require_guard=0 时跳过这个门槛（无 hook 环境下验证巡逻/捡箱用）。
    if (g_cfg.requireGuard && InterlockedCompareExchange(&g_guardActive, 0, 0) == 0) return;

    const DWORD now = GetTickCount();
    BotState& st = g_bot;

    Pos livePos{0, 0};
    const bool live = ReadTankPos(livePos);
    const Pos pos = live ? livePos : st.lastPos;

    std::vector<Crate> crates;
    std::string reason;
    if (!ReadCrates(crates, reason))
        BeatOnce(&g_kick, "箱表读取失败：%s（基址 0x%08X）", reason.c_str(), (unsigned)CrateTableBase());

    // v0.9.44：箱数必须与 crate_count 对上，否则本拍完全不动作。
    // 实测 0x0087F940 是线程栈，能「读出」61 组垃圾坐标；不拦住的话每拍都会
    // 把它们当目标、往 blacklist 里塞，同时反复构造/销毁 4096 元素的 vector ——
    // 堆被搅碎，而 MCV 展开成基地恰好要一次分配大量对象，于是在那一步崩掉。
    // v0.9.46：数量字段可能大于真箱数（CE 实测 15 vs 地图上 3 个），所以「不等 crate_count」
    // 从「本拍完全不动作」降级为「只警告一次仍继续」。硬闸只留一条：>256 组不动作，
    // 防止重演 v0.9.44 那种「几千组假目标把堆搅碎、MCV 展开时崩」的老问题。
    if (g_cfg.crateCount > 0 && (int)crates.size() != g_cfg.crateCount) {
        static volatile LONG s_cntKick = 0;
        BeatOnce(&s_cntKick, "箱数 %d ≠ crate_count=%d（基址 0x%08X）→ 照常尝试，候选见 cand[] 行",
                 (int)crates.size(), g_cfg.crateCount, (unsigned)CrateTableBase());
    }
    if ((int)crates.size() > 256) {
        BeatOnce(&g_kick, "箱数 %d > 256，判为非箱表 → 本拍不动作", (int)crates.size());
        return;
    }

    // 1) 已有目标：等它消失 / 超时拉黑 / 定期重发
    if (st.target.active) {
        bool alive = false;
        for (const Crate& cr : crates)
            if (cr.addr == st.target.addr) {
                alive = true;
                break;
            }
        if (!alive) {
            ++st.picked;
            st.lastPos = st.target.xy;
            st.target.active = false;
            Log("成功：箱子 0x%08X 已消失，位置 %d,%d（累计 %d）", st.target.addr,
                st.target.xy.first, st.target.xy.second, st.picked);
            return;
        }
        if ((now - st.target.started) > (DWORD)(g_cfg.timeoutSec * 1000)) {
            if (st.blacklist.size() < 2048)   // v0.9.44：上限，避免垃圾箱表把 map 撑爆
                st.blacklist[st.target.addr] = now + (DWORD)(g_cfg.blackTtlSec * 1000);
            else
                st.blacklist.clear();
            ++st.timeouts;
            st.target.active = false;
            Log("超时：0x%08X 拉黑 %.0f 秒", st.target.addr, g_cfg.blackTtlSec);
            return;
        }
        if (g_cfg.reissueSec > 0 && (now - st.target.lastIssue) >= (DWORD)(g_cfg.reissueSec * 1000)) {
            SendMove(st.target.xy);
            st.target.lastIssue = now;
            ++st.issued;
            Log("重发 → %d,%d", st.target.xy.first, st.target.xy.second);
        }
        return;
    }

    // 2) 找箱子：有坦克位置就按半径过滤；没有（tank.addr 未填）就退化为
    //    全图按坐标顺序捡 —— v0.4.0 起 mouse 模式不再依赖坦克地址。
    std::vector<Crate> cands;
    for (const Crate& cr : crates) {
        if (cr.cell < 0) continue;
        Pos p = CellXy(cr.cell);
        if (!ValidXy(p)) continue;
        const bool inRange = !live || (Dist(p, pos, g_cfg.metric) <= (double)g_cfg.radius);
        if (inRange) {
            auto it = st.blacklist.find(cr.addr);
            if (it == st.blacklist.end() || it->second <= now) cands.push_back(cr);
        }
    }
    if (!cands.empty()) {
        if (g_cfg.order == 0 && live) {
            std::sort(cands.begin(), cands.end(), [&](const Crate& a, const Crate& b) {
                double da = Dist(CellXy(a.cell), pos, g_cfg.metric);
                double db = Dist(CellXy(b.cell), pos, g_cfg.metric);
                if (da != db) return da < db;
                return a.cell < b.cell;
            });
        } else {
            // 没有坦克位置时「最近」无从谈起，按格坐标顺序走，保证确定性
            std::sort(cands.begin(), cands.end(),
                      [](const Crate& a, const Crate& b) { return a.cell < b.cell; });
        }
        const Crate first = cands[0];
        const Pos xy = CellXy(first.cell);
        const bool ok = SendMove(xy);
        ++st.issued;
        st.target.active = true;
        st.target.addr = first.addr;
        st.target.xy = xy;
        st.target.started = now;
        st.target.lastIssue = now;
        st.patrol.active = false;
        Log("下达：0x%08X cell=%d → %d,%d 距离 %.1f（半径内 %d 个）%s", first.addr, first.cell,
            xy.first, xy.second, Dist(xy, pos, g_cfg.metric), (int)cands.size(),
            ok ? "" : " [write=0，未实际下发]");
        return;
    }

    // 3) 巡逻
    if (!g_cfg.patrolEnable) return;
    if (st.patrol.active) {
        const bool arrived =
            (live && Dist(pos, st.patrol.xy, kCheb) <= 1.0) ||
            ((now - st.patrol.started) >= st.patrol.eta);
        if (arrived) {
            st.lastPos = st.patrol.xy;
            st.patrol.active = false;
            Log("巡逻到点 %d,%d", st.patrol.xy.first, st.patrol.xy.second);
            return;
        }
        if (g_cfg.reissueSec > 0 &&
            (now - st.patrol.lastIssue) >= (DWORD)(g_cfg.reissueSec * 1500)) {
            SendMove(st.patrol.xy);
            st.patrol.lastIssue = now;
            ++st.issued;
        }
        return;
    }

    const Pos dir = PickPatrolDir(g_cfg.patrolDir, st.hasLastDir ? &st.lastDir : nullptr,
                                  g_cfg.patrolAvoidBack);
    Pos pt{0, 0}, outDir{0, 0};
    if (!PatrolTarget(pos, dir, g_cfg.patrolSteps, pt, outDir)) {
        BeatOnce(&g_kick, "四周被地图边界挡住（%d,%d），原地等箱子", pos.first, pos.second);
        return;
    }
    const bool ok = SendMove(pt);
    ++st.issued;
    ++st.patrols;
    const double dist = Dist(pt, pos, kManhattan);
    const double etaSec = g_cfg.patrolSpeed > 0 ? dist / g_cfg.patrolSpeed * 1.6 + 2.0 : dist * 3.0;
    st.patrol.active = true;
    st.patrol.xy = pt;
    st.patrol.started = now;
    st.patrol.eta = (DWORD)(etaSec * 1000);
    st.patrol.lastIssue = now;
    st.lastDir = outDir;
    st.hasLastDir = true;
    Log("巡逻：半径 %d 内无箱子 → 向 %s 前进 %d 格 → %d,%d（预计 %.0f 秒）%s", g_cfg.radius,
        DirName(outDir).c_str(), (int)dist, pt.first, pt.second, etaSec,
        ok ? "" : " [write=0，未实际下发]");
}

// ============================================================
// v0.5.0：警戒检测 —— 挂在 Mission_Enter 的空闲分支（0x004D9427）上
//
// 为什么能拿地址：这个回调的 ESI 就是「正在切任务的单位对象」。参考插件
// BoardingDistance 用的同一落点、同一寄存器，所以坦克对象地址由 hook 直接给出，
// 不需要在 ini 里标定 [tank] addr。
//
// 判定「警戒」：读该单位 + [trigger] mission_off 的任务号，命中 guard_val_a /
// guard_val_b（默认 5 = Guard、11 = AreaGuard）即为警戒；离开这两个值即解除。
// 按 G 是你手动做的，程序只负责「看到任务变成警戒就开始、变走就停」。
// ============================================================

// v0.6.0（P0-3）：用「当前选中对象」做准入门槛。
// Mission_Enter 对所有阵营都触发，敌方 AI 单位按警戒也会命中，不校验就会转头去控制敌人。
static bool IsSelectedUnit(std::uint32_t self) {
    if (!g_cfg.selectAddr) return false;
    std::uint32_t sel = 0;
    // v0.9.53：0x122CF280 是 Ares 侧的绝对地址，不该跟着模块基址重定位 —— 先试原值。
    if (SafeRead32(g_cfg.selectAddr, &sel) && sel != 0) return sel == self;
    if (SafeRead32(Reb(g_cfg.selectAddr), &sel) && sel != 0) return sel == self;
    return false;
}

// 偏移未标定时的候选值 dump（v0.6.0：从 +0x20~+0x38 扩到 +0x00~+0x100，每单位只打一次）
static void DumpMissionCandidates(std::uint32_t self) {
    // v0.6.1：只对「当前选中单位」dump，并做 2 秒限流 —— 否则一进地图就按单位逐个打
    // 8 行（+0x00~+0x100），一局下来日志会爆。
    if (g_cfg.requireSelected && g_cfg.selectAddr && !IsSelectedUnit(self)) return;

    static std::uint32_t lastSelf = 0;
    static DWORD lastTime = 0;
    const DWORD nowT = GetTickCount();
    if (self == lastSelf && (nowT - lastTime) < 2000) return;
    lastSelf = self;
    lastTime = nowT;
    Log("guard: [trigger] mission_off 未标定 —— 单位 %08X 的 +0x00~+0x100 原始值：", self);
    for (int blk = 0; blk < 0x100; blk += 32) {
        char buf[700];
        int off = std::snprintf(buf, sizeof(buf), "  +0x%02X:", blk);
        for (int i = 0; i < 32; i += 4) {
            std::uint32_t v = 0;
            const int rel = blk + i;
            if (SafeRead32(self + (std::uint32_t)rel, &v))
                off += std::snprintf(buf + off, sizeof(buf) - (size_t)off, " +%02X=%u", rel, v);
            else
                off += std::snprintf(buf + off, sizeof(buf) - (size_t)off, " +%02X=~~", rel);
            if (off >= (int)sizeof(buf) - 20) break;
        }
        Log("%s", buf);
    }
    Log("guard: 按 G 前后各看一次，哪个偏移按下后变成 5（或 11）就是 mission_off");
}

static void CheckGuard(std::uint32_t self) {
    if (!self) return;

    if (!g_cfg.guardOff) {
        DumpMissionCandidates(self);
        return;
    }

    std::uint32_t mv = 0;
    if (!SafeRead32(self + (std::uint32_t)g_cfg.guardOff, &mv)) return;

    const bool isGuard = ((int)mv == g_cfg.guardValA) || ((int)mv == g_cfg.guardValB);
    if (isGuard) {
        // 准入校验：先比 [tank] addr，再比「当前选中对象」
        if (g_cfg.requireTank && g_cfg.tankAddr && self != g_cfg.tankAddr) return;
        if (g_cfg.requireSelected && g_cfg.selectAddr && !IsSelectedUnit(self)) {
            static volatile LONG s_selSkip = 0;
            BeatOnce(&s_selSkip, "guard: 单位 %08X 进警戒但不是当前选中对象 → 忽略（require_selected）", self);
            return;
        }
        InterlockedExchange(&g_guardUnit, (LONG)self);
        if (InterlockedExchange(&g_guardActive, 1) == 0)
            Log("guard: 单位 %08X 进入警戒（mission=%u）→ 开始捡箱", self, mv);
    } else {
        // 只有「当前记录的那个单位」自己离开警戒才算解除，别的单位切任务不影响
        if (self == (std::uint32_t)InterlockedCompareExchange(&g_guardUnit, 0, 0)) {
            // v0.6.1（P0）：我们自己下发的 MoveTo 会把 mission 变成 Move(2)/QMove(3)，
            // 这不是玩家取消警戒。不排除掉的话，第一单下达后机器人会把自己关掉：
            //   按 G → 5 → active=1 → Tick → SendMove → mission=2 → 下次进来读到 2 → 解除。
            const bool ourMove = (g_bot.target.active || g_bot.patrol.active) &&
                                 (mv == 2u || mv == 3u);
            if (!ourMove) {
                InterlockedExchange(&g_guardUnit, 0);
                if (InterlockedExchange(&g_guardActive, 0) == 1)
                    Log("guard: 单位 %08X 警戒解除（mission=%u）→ 停止捡箱", self, mv);
            }
        }
    }
}

// ============================================================
// 初始化（只做一次）：定位目录、读 ini、打印配置
// ============================================================

static void EnsureInit() {
    // v0.9.19：回退为「非阻塞」。v0.9.17 的三态版本会让调用方 Sleep(1) 最多等 3 秒，
    // 而 EnsureInit 在 hook 回调（游戏主线程）里也会被调用 —— 主线程被卡住，
    // 表现就是「游戏启动不了」。现在只有抢到 0 的那个线程负责加载，其余线程立即返回。
    const LONG st = InterlockedCompareExchange(&g_inited, 1, 0);
    if (st != 0) return;

    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* slash = std::strrchr(exe, '\\');
    if (slash) *(slash + 1) = '\0';
    else exe[0] = '\0';

    std::snprintf(g_iniPath, MAX_PATH, "%sAutoCrateHook.ini", exe);
    std::snprintf(g_logPath, MAX_PATH, "%sAutoCrateHook.log", exe);

    BeatOnce(&g_kick, "init: ini=%s log=%s", g_iniPath, g_logPath);

    if (!LoadCfg(g_cfg)) {
        BeatOnce(&g_kick, "配置读取失败，后面只做心跳，不动作");
    }
    // v0.9.2：已按真实基址适配过就不要再用 ini 的原值覆盖 ——
    // 否则 reloc 算出的「跳回 / 补调」会被重置回 0x004D942C / 0x0070D8F0，整套平移白做。
    if (!g_hookAdapted) {
        g_resumeAddr = g_cfg.resumeAddr;
        g_vanillaCall = g_cfg.vanillaCall;
    }

    // v0.8.4：ini 已读，立刻算 delta —— 后面所有 addr(...) 诊断与实际读取都按它换算
    EnsureRebase();

    Log("配置：半径 %d（%s）顺序 %s 巡逻 %s write %s interval %.2fs", g_cfg.radius,
        g_cfg.metric == kCheb ? "chebyshev" : (g_cfg.metric == kManhattan ? "manhattan" : "euclid"),
        g_cfg.order == 0 ? "nearest" : "list", g_cfg.patrolEnable ? "on" : "off",
        g_cfg.write ? "on" : "off(只看不动)", g_cfg.intervalSec);
    Log("map: obj=0x%08X 候选偏移 %d 个 stride=0x%X cell=+0x%X slots=%d 地图 %dx%d 指针槽=%s",
        g_cfg.mapObj, (int)(g_cfg.crateOffCands.empty() ? 1 : g_cfg.crateOffCands.size()),
        (unsigned)g_cfg.crateStride, (unsigned)g_cfg.crateCellOff, g_cfg.crateSlots,
        g_mapW, g_mapH, g_cfg.mapObjIsPtr ? "1" : "0");
    Log("exec: moveto_vt_off=0x%X write=%s | 坦克 0x%08X 坐标 +0x%X/+0x%X 跳回 0x%08X 补调 0x%08X",
        (unsigned)g_cfg.execVtOff, g_cfg.write ? "1（真下达）" : "0（只看不动）",
        g_cfg.tankAddr, (unsigned)g_cfg.offX, (unsigned)g_cfg.offY, g_resumeAddr, g_vanillaCall);
    Log("units: foot_array=0x%08X count+0x%X max=%d dump=%s | 格坐标 +0x%X 血量 +0x%X",
        (unsigned)g_cfg.footArray, (unsigned)g_cfg.footCountOff, g_cfg.unitListMax,
        g_cfg.dumpUnits ? "on" : "off", (unsigned)g_cfg.cellOff, (unsigned)g_cfg.hpOff);
    Log("trigger: mission_off=%d 选中校验=%s(0x%08X) 要求tank=%s",
        g_cfg.guardOff, g_cfg.requireSelected ? "on" : "off", g_cfg.selectAddr,
        g_cfg.requireTank ? "on" : "off");

    if (!g_cfg.tankAddr) Log("注意：tank.addr 还是 0；v0.6.0 由 hook 给的选中单位驱动，可以留空");
    if (!g_cfg.write) Log("注意：exec.write=0，只算不动（先确认 moveto_vt_off 正确再开）");

    // v0.7.3：把关键地址的页状态一次打全。实机已经出现 `diag-slot: 0087F940=~~`
    // （读失败），说明社区那套偏移未必适用于这份 Ares 3.0 的 exe ——
    // 下面这组 addr(...) 行就是判据：State=RESERVE/FREE 即该地址无效，必须标定。
    // v0.8.4：原值 与 rebase 后 各打一次 —— 哪一组是 COMMIT，哪一组就是对的地址
    DumpProcessIdentity();   // v0.9.50：先证明「我是哪个进程」
    DumpModules();           // v0.9.50：再证明「这个进程里有哪些映像、多大」
    LogAddrState("map_obj", g_cfg.mapObj);
    if (Reb(g_cfg.mapObj) != g_cfg.mapObj) LogAddrState("map_obj@rebase", Reb(g_cfg.mapObj));
    LogAddrState("select", g_cfg.selectAddr);
    if (Reb(g_cfg.selectAddr) != g_cfg.selectAddr) LogAddrState("select@rebase", Reb(g_cfg.selectAddr));
    if (!g_cfg.crateOffCands.empty()) {
        for (std::size_t i = 0; i < g_cfg.crateOffCands.size(); ++i) {
            char tag[40];
            std::snprintf(tag, sizeof(tag), "crate+0x%X", (unsigned)g_cfg.crateOffCands[i]);
            LogAddrState(tag, g_cfg.mapObj + (std::uint32_t)g_cfg.crateOffCands[i]);
            if (Reb(g_cfg.mapObj) != g_cfg.mapObj) {
                char tag2[48];
                std::snprintf(tag2, sizeof(tag2), "crate+0x%X@rebase", (unsigned)g_cfg.crateOffCands[i]);
                LogAddrState(tag2, Reb(g_cfg.mapObj + (std::uint32_t)g_cfg.crateOffCands[i]));
            }
        }
    } else {
        LogAddrState("crate(单值)", g_cfg.mapObj + (std::uint32_t)g_cfg.crateOff);
        if (Reb(g_cfg.mapObj) != g_cfg.mapObj)
            LogAddrState("crate(单值)@rebase", Reb(g_cfg.mapObj + (std::uint32_t)g_cfg.crateOff));
    }
    if (g_cfg.tankAddr) LogAddrState("tank", g_cfg.tankAddr);
    InterlockedExchange(&g_inited, 2);   // v0.9.17：配置完整可用，等待方才会继续
}

// 热键：边沿触发，按住不连发
static bool HotkeyEdge(int vk, bool& prev) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !prev;
    prev = down;
    return edge;
}

static void StepIfDue() {
    static int s_prevInGameLog = -1;   // v0.9.43：-1 = 还没打过 ingame: 行
    if (g_cfg.dumpUnits) DumpUnitList();   // v0.9.53：顺带把单位列表打到日志（30 秒一次）
    // v0.7.0：配置加载挪到这里，不能只挂在 hook 回调里 ——
    // 实机日志证实 .inj 未生效时 hook 从不被调用，EnsureInit 于是不执行，
    // ini 里的 tank.addr / radius / crate_offs 全部等于没写（跑的是代码默认值）。
    // EnsureInit 内部有 g_inited 幂等保护，hook 与线程都调也只会加载一次。
    EnsureInit();

    // v0.9.10：回调不再打日志，这里代报「首次被调用」，并采样它交出的单位。
    // 放在线程里做，回调就彻底不碰文件与容器。
    {
        static LONG s_hbReported = 0;
        const LONG shits = InterlockedCompareExchange(&g_syringeHits, 0, 0);
        if (shits > 0 && InterlockedExchange(&s_hbReported, 1) == 0)
            RawLog("hb: AutoCrate_Tick 首次被调用（由线程代报；回调本身不写日志、不分配）");
        const std::uint32_t hu = (std::uint32_t)InterlockedCompareExchange(&g_hookUnit, 0, 0);
        if (hu) NoteUnitSeen(hu);
    }

    static bool f9 = false, f10 = false;
    if (HotkeyEdge(VK_F9, f9)) {
        const LONG now = InterlockedCompareExchange(&g_paused, 0, 0);
        InterlockedExchange(&g_paused, now ? 0 : 1);
        RawLog(now ? "继续" : "暂停");
    }
    if (HotkeyEdge(VK_F10, f10)) {
        InterlockedExchange(&g_stop, 1);
        RawLog("F10，停止动作（DLL 仍留在进程内）");
    }
    if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) return;
    if (InterlockedCompareExchange(&g_paused, 0, 0) != 0) return;

    const DWORD now = GetTickCount();
    if (g_lastStep && (now - g_lastStep) < (DWORD)(g_cfg.intervalSec * 1000)) return;

    // v0.6.0（P0-2）：即便线程与 hook 同时驱动，也只允许一个进入 Tick，
    // 否则会双重下达、g_bot 状态互踩。
    static volatile LONG s_stepLock = 0;
    if (InterlockedCompareExchange(&s_stepLock, 1, 0) != 0) return;

    // v0.7.0：线程驱动（没有 hook）时，用 ini 的 tank.addr 自己检测警戒 ——
    // 否则 require_guard=1 下永远等不到 g_guardActive，Tick 首句就一直 return。
    // v0.7.2：tank.addr=0 时 CheckGuard 会第一行就 return（if(!self) return），
    // 表现就是「一切正常但什么都不做」。这里直接把原因和两条出路打出来，免得瞎猜。
    if (g_cfg.requireGuard && InterlockedCompareExchange(&g_lastDriver, 0, 0) == 1) {
        if (!g_cfg.tankAddr) {
            static volatile LONG s_noTank = 0;
            BeatOnce(&s_noTank,
                     "guard: 线程驱动但 [tank] addr=0 —— 无法做警戒检测，Tick 会一直空转。"
                     "二选一：① 把坦克地址填进 [tank] addr；② 把 [trigger] require_guard 设 0 直接跑");
        } else {
            CheckGuard(ActiveTankAddr());
        }
    }

    g_lastStep = now;
    Tick();

    // ---- 周期心跳（v0.3.12，每 10 秒一行）----
    // 用来区分三种情况，省得只看「没有下达」就以为没在跑：
    //   ① 在跑、箱子读得到  → 应该看到「下达」
    //   ② 在跑、箱子链读不到 → base / next_off / cell_off 没标定对
    //   ③ 坦克位置读不到     → tank.addr 或 off_x / off_y 没标定对
    static DWORD lastBeat = 0;
    static int beatNo = 0;
    if (!lastBeat || (now - lastBeat) >= 10000) {
        lastBeat = now;
        ++beatNo;

        std::vector<Crate> beatCrates;
        std::string beatWhy;
        ReadCrates(beatCrates, beatWhy);
        Pos p{0, 0};
        const bool havePos = ReadTankPos(p);

        const LONG drv = InterlockedCompareExchange(&g_lastDriver, 0, 0);
        Log("beat #%d: 箱子 %d 个（%s） 坦克位置 %s 已捡 %d 超时 %d 下达 %d 巡逻 %d 驱动=%s", beatNo,
            (int)beatCrates.size(), beatWhy.c_str(),
            havePos ? "读到" : "读不到（tank.addr 或 off_x/off_y 未标定）", g_bot.picked,
            g_bot.timeouts, g_bot.issued, g_bot.patrols,
            drv == 0 ? "hook" : (drv == 1 ? "线程" : "无（hook 未调用且线程未起）"));

        // v0.9.3：hook 还活着吗、被走过几次。
        // 装上了但一直 0 次 → 这个 call 属「单位进出建筑/运输载具」的处理，
        // 框选坦克、按警戒键都不走它。那是 hook 点选错了，不是没装上。
        // 这里不用 __try —— 本函数有 std::vector / std::string 局部对象，混用会 C2712。
        {
            const LONG hits = InterlockedCompareExchange(&g_hookHits, 0, 0);
            const std::uint32_t ta = g_hookTarget;
            MEMORY_BASIC_INFORMATION hmbi;
            const char* st = "读不到";
            bool readable = false;
            if (VirtualQuery((LPCVOID)(std::uintptr_t)ta, &hmbi, sizeof(hmbi)) == sizeof(hmbi)) {
                readable = (hmbi.State == MEM_COMMIT) &&
                           (hmbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                            PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
            }
            if (readable) {
                const unsigned char b0 = *(const unsigned char*)(std::uintptr_t)ta;
                st = (b0 == 0xE9) ? "E9 仍在（没被覆盖）"
                                  : (b0 == 0xE8 ? "还是原版 E8（未安装）" : "首字节已被改写");
            }
            const LONG shits = InterlockedCompareExchange(&g_syringeHits, 0, 0);
            Log("hookstat #%d: 目标=%08X %s，selfhook 调用 %ld 次，Syringe 回调 %ld 次", beatNo,
                (unsigned)ta, st, (long)hits, (long)shits);
        }

        // v0.9.31：启动后先普查一次 PE 映像（判断壳是否把原版 gamemd 解包到了别处）。
        if (g_imgScanStage == 0) { ScanImageCandidates("启动后"); g_imgScanStage = 1; }

        // v0.9.33 起按表尾结构反查箱表基址（不依赖模块基址，匿名内存也能找到）。
        // v0.9.36：改成轮次制。v0.9.33/35 是第 1 拍（启动 3 秒、还在主菜单）扫一次就锁死，
        // 扫出来的 12 个候选全在 0x000100EC 这类低地址垃圾区，而且之后再也不扫。
        // 现在每 20 秒扫一轮、每轮都试读，直到采纳成功或 find_wait_sec 超时。
        // v0.9.43：先判断是否已进入对局。菜单/选图/加载阶段做反查只会扫出一堆垃圾候选，
        // 而且这个判断也决定日志里 ingame: 那行 —— 之后排查「为什么箱表读不到」先看它。
        char iwhy[200];
        PollIngameHotkey();
        const bool inGame = IsInGameNow(iwhy, sizeof(iwhy));
        if ((int)inGame != s_prevInGameLog) {
            s_prevInGameLog = (int)inGame;
            Log("ingame: %s（依据：%s）", inGame ? "已进入对局" : "不在对局（菜单/加载中）", iwhy);
        }
        if (inGame && g_cfg.findTable && !g_findAdopted) {
            const DWORD nowf = GetTickCount();
            if (!s_findDeadline) {
                const int ws = g_cfg.findWaitSec > 0 ? g_cfg.findWaitSec : 600;
                s_findDeadline = nowf + (DWORD)ws * 1000u;
            }
            if (nowf >= s_findDeadline) {
                Log("find: 反查超时（已跑 %d 轮、共 %d 秒）—— 若对局还没开始，把 [map] find_wait_sec 调大",
                    g_findRound, g_cfg.findWaitSec);
                g_findAdopted = false;
                g_cfg.findTable = 0;      // 本局不再扫，避免日志刷屏
            } else if (!s_findLastScan || (DWORD)(nowf - s_findLastScan) >= 20000u) {
                s_findLastScan = nowf;
                ++g_findRound;
                Log("find: 第 %d 轮（第 %d 拍，约 %d 秒）开始反查……", g_findRound, beatNo, beatNo * 10);
                TryAdoptTableByFind(g_findRound);
            }
        }

        // v0.9.28：箱表时机状态机 —— 只有「清零 → 重新有值」跃迁之后才标定，
        // 避开主菜单里上一局留下的残留值（实测：进游戏前有值、进图加载全 00、进图后重新生成）。
        UpdateCrateTableTiming(beatNo);

        // v0.9.31：tblstat 挪到状态机之后 —— 原来打在状态机前面，永远滞后一拍。
        {
            int tnz = 0, tno = 0, tst = -1;
            GetCrateTblStatus(&tnz, &tno, &tst);
            Log("tblstat #%d: 箱表=%s(@0x%08X) 非零DWORD=%d 第%d局 标定=%s", beatNo,
                tst == -2 ? "未提交（还在主菜单/加载中）"
                          : (tst == -3 ? "已释放（换图中）"
                                       : (tst < 0 ? "读不到"
                                                  : (tst == 0 ? "全零（加载中/未开局）" : "有值"))),
                (unsigned)CrateTableBase(), tnz, tno, g_calibDone ? "已完成" : "未完成");
        }

        // v0.9.20：首轮扫描提前到第 2 拍（约 20 秒）。
        // v0.9.19 实机日志只跑到第 11 拍（110 秒），而首轮定在第 20 拍（200 秒）——
        // 结果 scan:/str:/xref: 一行都没出现，用户拿不到任何箱表线索。
        // 现在第 2 拍先扫一次（快出结果），不合格再按 20/40/60 拍重试；
        // 每拍间隔约 10 秒。低址文本噪声由 ASCII 判定 + 256 槽空值验证挡住，
        // 早期扫描即使撞上主菜单也只会「无合格候选」，不会污染结论。
        if (g_cfg.autoScan && beatCrates.empty()) {
            static int s_scanRound = 0;
            static const int kScanDue[4] = {2, 20, 40, 60};
            if (s_scanRound < 4 && beatNo >= kScanDue[s_scanRound]) {
                const int round = s_scanRound + 1;
                ++s_scanRound;
                Log("scan: 第 %d 轮扫描（第 %d 拍，约 %d 秒）——进入对局后地图上放 1~2 个宝箱最准",
                    round, beatNo, beatNo * 10);
                if (LogCrateCandidates() > 0) {
                    s_scanRound = 4;
                    RawLog("scan: 已找到结构合格的候选，停止后续轮次；把上面给的 map_obj 填进 ini 后重启即可");
                } else if (s_scanRound < 4) {
                    Log("scan: 本轮无合格候选，下一轮在第 %d 拍（约 %d 秒后）",
                        kScanDue[s_scanRound], (kScanDue[s_scanRound] - beatNo) * 10);
                }
            }
        }

        // v0.9.7：每拍实时探 map_obj 与「首槽 cell」。
        // 之前只在 EnsureInit 那一刻看过页状态；而 diag-slot 用 SafeRead32（直接解引用）报 ~~、
        // addr(...) 用 ReadProcessMemory 却读得到 —— 这里统一用 ReadProcessMemory 对照。
        {
            const std::uint32_t ma = Reb(g_cfg.mapObj);
            const int co = g_cfg.comboOff.empty() ? g_cfg.crateOff : g_cfg.comboOff[0];
            const int cc = g_cfg.comboCell.empty() ? g_cfg.crateCellOff : g_cfg.comboCell[0];
            const std::uint32_t ca = ma + (std::uint32_t)co + (std::uint32_t)cc;
            std::uint32_t hdr = 0, cv = 0;
            SIZE_T g1 = 0, g2 = 0;
            const bool okH = ma && ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)ma,
                                                     &hdr, 4, &g1) && g1 == 4;
            const bool okC = ma && ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)ca,
                                                     &cv, 4, &g2) && g2 == 4;
            Log("mapstat #%d: map_obj=0x%08X 头=%s 首槽cell@0x%08X=%s", beatNo, (unsigned)ma,
                okH ? "读到" : "读不到", (unsigned)ca, okC ? "读到" : "读不到");
            if (okC)
                Log("mapstat #%d: cell=0x%08X → x=%d y=%d %s", beatNo, (unsigned)cv,
                    (int)(cv & 0xFFFF), (int)((cv >> 16) & 0xFFFF),
                    (cv == 0xFFFFFFFFu) ? "（空标记）" : "（有坐标）");
        }
        if (havePos)
            Log("beat #%d: 坦克在 %d,%d，半径 %d 格，write=%s", beatNo, p.first, p.second,
                g_cfg.radius, g_cfg.write ? "1（会真的下发）" : "0（只看不动）");

        // ---- v0.3.20 标定诊断：把原始读数直接打出来 ----
        // 箱链为什么读不到，看这一行就够了：
        //   某个槽打出 00000000 → 该地址读得到、但链是空的（基址可能对、箱子确实没有）
        //   某个槽打出 87xxxxxx 之类 → 像指针，值得把 [game] base 改成它再试
        //   某个槽打出 ~~ → 该地址根本不可读（基址错、或换局后地址变了）
        if (!g_cfg.diagSlots.empty()) {
            char buf[600];
            int off = std::snprintf(buf, sizeof(buf), "diag-slot #%d:", beatNo);
            for (std::size_t i = 0; i < g_cfg.diagSlots.size(); ++i) {
                if (off < 0 || off >= (int)sizeof(buf) - 24) break;
                const std::uint32_t a = g_cfg.diagSlots[i];
                std::uint32_t v = 0;
                if (SafeRead32(a, &v))
                    off += std::snprintf(buf + off, sizeof(buf) - off, " %08X=%08X", a, v);
                else
                    off += std::snprintf(buf + off, sizeof(buf) - off, " %08X=~~", a);
            }
            Log("%s", buf);
        }

        // 坦克为什么读不到：addr=0 时压根不读（见 ReadTankPos 第一行），
        // 所以这一行会直接把「还没填地址」这件事说出来；填了地址则打出两个原始 lepton 值。
        if (!g_cfg.tankAddr) {
            Log("diag-tank #%d: [tank] addr=0 —— 未指定坦克，现在只做检测，不会控制任何单位", beatNo);
        } else {
            std::uint32_t xr = 0, yr = 0;
            const bool rx = SafeRead32(g_cfg.tankAddr + (std::uint32_t)g_cfg.offX, &xr);
            const bool ry = SafeRead32(g_cfg.tankAddr + (std::uint32_t)g_cfg.offY, &yr);
            Log("diag-tank #%d: addr=%08X raw[+%X]=%s raw[+%X]=%s", beatNo, g_cfg.tankAddr,
                (unsigned)g_cfg.offX, rx ? "ok" : "不可读", (unsigned)g_cfg.offY,
                ry ? "ok" : "不可读");
            if (rx && ry)
                Log("diag-tank #%d: lepton x=%u y=%u → cell %d,%d（若与坦克实际所在格不符，说明 off_x/off_y 不对）",
                    beatNo, xr, yr, LeptonToCell(xr), LeptonToCell(yr));
        }

        // v0.8.0：最近 30 秒出现过的单位地址 —— 「哪些坦克被框选/被命令」的直接证据，
        // 不需要任何 ini 地址。框选一批坦克后，这批地址就会在这里列出来；
        // 把其中一辆的地址填进 [tank] addr，就完成了「指定坦克」这一步。
        {
            const DWORD cutoff = now - 30000;
            std::string ulist;
            int un = 0;
            // v0.9.17：与 NoteUnitSeen（hook 线程）共用同一个 map，遍历+erase 必须持锁
            SeenLock();
            for (std::map<std::uint32_t, DWORD>::iterator it = g_seenUnits.begin();
                 it != g_seenUnits.end(); ) {
                if ((long)(it->second - cutoff) < 0) { it = g_seenUnits.erase(it); continue; }
                char one[16];
                std::snprintf(one, sizeof(one), " %08X", it->first);
                ulist += one;
                ++un;
                ++it;
            }
            SeenUnlock();   // 写日志要落盘，先把锁放掉
            if (un) Log("units #%d: 最近30秒 %d 个单位（被框选/被命令的）:%s",
                        beatNo, un, ulist.c_str());
        }
    }

    InterlockedExchange(&s_stepLock, 0);   // v0.6.0：释放步进锁
}

// ============================================================
// hook 回调：0x004D9427（mov ecx,esi / call 0x70D8F0）
//
// v0.6.0 顺序调整（P0-1 后半 + 建议 6/7）：
//   ① 先补调被覆盖的 0x70D8F0（this = ESI），再跑自己的逻辑 ——
//      不能在单位自己的 Mission_Enter 里改它的任务，否则容易和引擎任务状态打架。
//   ② 嵌套时仍然补调原函数，只是不再跑自己的 Step ——
//      以前直接 return 会让那次嵌套进入的游戏逻辑整段丢失。
//   ③ EAX 直接沿用补调返回值，不再拼掩码。
// ============================================================

typedef bool(__thiscall* UpdateEnterFn)(void* self);

// v0.9.6：Syringe 那条 hook 必须用「原地址」常量。
// 它装在 0x004D9427，返回必须回到 0x004D942C，补调必须是 0x0070D8F0。
// 一旦被 reloc 平移成 0x024AFAE5 / 0x02683FA9，跳过去就是另一段代码 ——
// v0.9.4 实机「坦克进入载具时游戏崩溃」的根因就在这里。
static const std::uint32_t kResumeSyringe = 0x004D942C;
static const std::uint32_t kVanillaSyringe = 0x0070D8F0;

EXPORT_FUNC(AutoCrate_Tick) {
    // v0.9.10：回调压到极限 —— 只有原子操作、一次补调、一次返回。
    // 不分配内存（不用 std::map/std::string）、不写文件（不打日志）、不用 __try
    //（SEH 与 C++ EH 混用本身就有风险）。日志与单位记录全部交给工作线程。
    // 这样即使引擎在 Mission_Enter 内部状态很脆，我们也只是「过一下手」。
    const std::uintptr_t self = (std::uintptr_t)R->ESI();
    InterlockedIncrement(&g_syringeHits);

    if (InterlockedExchange(&g_inHook, 1) != 0) {
        bool rn = false;
        if (self)
            rn = ((UpdateEnterFn)(std::uintptr_t)kVanillaSyringe)((void*)self);
        R->EAX((std::uint32_t)rn);
        return (DWORD)kResumeSyringe;
    }

    if (self) {
        InterlockedExchange(&g_hookUnit, (LONG)self);
        InterlockedIncrement(&g_hookSeen);
    }

    bool ret = false;
    if (self)
        ret = ((UpdateEnterFn)(std::uintptr_t)kVanillaSyringe)((void*)self);
    R->EAX((std::uint32_t)ret);

    InterlockedExchange(&g_lastDriver, 0);
    InterlockedExchange(&g_inHook, 0);
    return (DWORD)kResumeSyringe;
}

// v0.9.4 起：g_hookTarget 已进一步前移到 g_hookAdapted 旁（StepIfDue 的心跳要读它，
// 而 StepIfDue 在本文件靠前位置）。这里只剩后面才会用到的几个。
static std::uint32_t g_retEax = 0;                  // 原函数返回值（跨寄存器带回）
static void(__cdecl* g_pfnThunk)(unsigned) = nullptr;
static volatile LONG g_selfHookInstalled = 0;
static volatile LONG g_relocAdapted = 0;            // v0.9.1：重定位适配只跑一次
// （v0.9.2：g_hookAdapted 已前移到 g_vanillaCall 附近定义，此处不重复定义）

static bool BytesEq(const unsigned char* a, const unsigned char* b, int n) {
    for (int i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}

// ============================================================
// v0.9.1：加壳版自救 —— 自己找出真实代码在哪
//
// v0.9.0 实机已证明：运行时主模块 SizeOfImage=0x52000（328 KB）、DllChar=0x8100，
// 而用户上传的 gamemd.exe 是 SizeOfImage=0x793000 / DllChar=0x0000。
// 328 KB 的主映像 + NX 标志 = 典型的壳（3DM 整合版）；壳先跑，再把真实程序
// 解压到别处执行，所以 0x4D9427 / 0x0087F7E8 这些「相对 0x400000 的地址」全部落空。
//
// 关键性质：整体平移不改变 call 的**相对**偏移。原版 `call 0x70D8F0` 的 5 个字节
// E8 C4 44 23 00 在壳解压后仍然原样存在，只是落在另一个基址上。
// 所以：全地址空间搜这 5 个字节 → 命中处就是真实 hook 点，同时得到 delta。
// 找到后把 hook 目标、跳回地址、被覆盖的 call 目标一起平移，后续全部按真实地址走。
// ============================================================

static void AdaptToRelocatedExe() {
    if (InterlockedCompareExchange(&g_relocAdapted, 1, 0) != 0) return;

    const unsigned char want[5] = {0xE8, 0xC4, 0x44, 0x23, 0x00};
    unsigned char cur[5] = {0, 0, 0, 0, 0};
    bool curOk = false;
    __try {
        const unsigned char* s = (const unsigned char*)(std::uintptr_t)g_hookTarget;
        for (int i = 0; i < 5; ++i) cur[i] = s[i];
        curOk = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        curOk = false;
    }
    if (curOk && BytesEq(cur, want, 5)) return;   // 原版就在原位，无需搜索

    char buf[420];
    std::snprintf(buf, sizeof(buf),
                  "reloc: 0x%08X 处不是原版（%02X %02X %02X %02X %02X），开始全内存搜索原版 call",
                  (unsigned)g_hookTarget,
                  curOk ? cur[0] : 0, curOk ? cur[1] : 0, curOk ? cur[2] : 0,
                  curOk ? cur[3] : 0, curOk ? cur[4] : 0);
    RawLog(buf);

    if (!g_cfg.selfHookScanReloc) {
        RawLog("reloc: [selfhook] scan_reloc=0，不搜索");
        return;
    }

    std::uint32_t hits[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int nh = 0;
    std::uint32_t best = 0;

    MEMORY_BASIC_INFORMATION mbi;
    std::uintptr_t addr = 0x00010000;
    while (addr < 0x7FFF0000) {
        if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) != sizeof(mbi)) break;
        const std::uintptr_t rbase = (std::uintptr_t)mbi.BaseAddress;
        const std::uintptr_t rsize = (std::uintptr_t)mbi.RegionSize;
        if (rsize == 0) break;

        const DWORD prot = mbi.Protect;
        const bool readable = (mbi.State == MEM_COMMIT) &&
                              (prot & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                       PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
        // 单块超过 256 MB 的多半是异常映射，跳过以免长时间占用
        if (readable && rsize <= 0x10000000) {
            const unsigned char* p = (const unsigned char*)rbase;
            __try {
                for (std::uintptr_t i = 0; i + 5 <= rsize; ++i) {
                    if (p[i] == want[0] && p[i + 1] == want[1] && p[i + 2] == want[2] &&
                        p[i + 3] == want[3] && p[i + 4] == want[4]) {
                        if (nh < 8) hits[nh++] = (std::uint32_t)(rbase + i);
                        if (nh >= 8) break;
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                // 这块读保护有问题，跳过
            }
        }
        const std::uintptr_t next = rbase + rsize;
        if (next <= addr) break;
        addr = next;
        if (nh >= 8) break;
    }

    if (nh == 0) {
        RawLog("reloc: 全内存没找到原版 call —— 真实代码可能被加密/压缩成非原样，或壳会二次改动");
        return;
    }

    // 优先选「命中 +5 处是 84 C0」的那个（原版 call 后面紧跟 test al,al）
    for (int i = 0; i < nh; ++i) {
        unsigned char nxt[2] = {0, 0};
        bool ok = false;
        __try {
            const unsigned char* q = (const unsigned char*)(std::uintptr_t)(hits[i] + 5);
            nxt[0] = q[0];
            nxt[1] = q[1];
            ok = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        if (ok && nxt[0] == 0x84 && nxt[1] == 0xC0) {
            best = hits[i];
            break;
        }
    }
    if (!best) best = hits[0];

    const std::int32_t delta = (std::int32_t)((std::intptr_t)best - (std::intptr_t)0x004D9427);
    g_hookTarget = best;
    g_resumeAddr = (std::uint32_t)((std::intptr_t)0x004D942C + delta);
    g_vanillaCall = (std::uint32_t)((std::intptr_t)0x0070D8F0 + delta);

    // v0.9.2：置位后，ini 里的原值（0x004D9427 / 0x004D942C / 0x0070D8F0）不再覆盖这三项。
    // v0.9.1 就是漏了这一步 —— 日志已算出 0x0247FADC，却又被 ini 值抹回去，白忙一场。
    InterlockedExchange(&g_hookAdapted, 1);

    std::snprintf(buf, sizeof(buf),
                  "reloc: 命中 %d 处，采用 0x%08X（delta=%s%X）→ hook 点 0x%08X / 跳回 0x%08X / 补调 0x%08X",
                  nh, (unsigned)best, delta < 0 ? "-" : "+",
                  (unsigned)(delta < 0 ? -delta : delta),
                  (unsigned)g_hookTarget, (unsigned)g_resumeAddr, (unsigned)g_vanillaCall);
    RawLog(buf);
}

// ============================================================
// v0.9.0：自己做 inline hook，彻底绕开 Syringe 的 .inj
//
// 依据 —— gamemd.exe 静态核对（md5 fe2301a1f48841aa084aade100b25335，4,813,072 B）：
//   · DllCharacteristics = 0x0000   → 未设 DYNAMIC_BASE
//   · 节表只有 .text/.rdata/.data/.rsrc，**没有 .reloc**
//   → 物理上不可能被 ASLR 重定位，必然加载在 0x400000，delta 恒为 0。
//   · 0x004D9427 静态字节 = E8 C4 44 23 00（call 0x70D8F0），地址完全正确。
// 于是运行时「Protect=0x4 + 全零」只剩一种解释：有东西把 5 个字节写成了 0。
// 在 .inj 这条路上，Syringe 把导出名解析成 0 地址之后，写进去的就是 5 个零。
// 结论：不再指望它，自己 VirtualProtect + 写 E9 rel32。
//
// 覆盖 5 字节（原 call），跳回 0x004D942C；原 call 的语义由 thunk 用函数指针补调，
// 返回值经 g_retEax 带回 EAX —— 后续 `84 C0 / test al,al` 照旧生效。
// （v0.9.1：g_hookTarget / g_retEax / g_pfnThunk / g_selfHookInstalled / BytesEq
//   已提前到本文件 v0.9.1 块之前定义，这里不再重复）

// thunk 主体：顺序与原 AutoCrate_Tick 完全一致（先补调、再自己的事）
static void __cdecl CrateTickThunk(unsigned self) {
    // v0.9.3：任何一次进入都计数（含嵌套），用来回答「这个 call 到底被走过没有」
    InterlockedIncrement(&g_hookHits);
    if (InterlockedExchange(&g_inHook, 1) != 0) {
        bool ret = false;
        if (g_vanillaCall && self)
            ret = ((UpdateEnterFn)(std::uintptr_t)g_vanillaCall)((void*)self);
        g_retEax = (std::uint32_t)ret;
        return;
    }
    BeatOnce(&g_kick, "hb: selfhook 首次进入（0x004D9427）");
    EnsureInit();

    bool ret = false;
    if (g_vanillaCall && self)
        ret = ((UpdateEnterFn)(std::uintptr_t)g_vanillaCall)((void*)self);
    g_retEax = (std::uint32_t)ret;

    NoteUnitSeen(self);
    CheckGuard(self);
    InterlockedExchange(&g_lastDriver, 0);   // 标记本次由 hook 驱动
    StepIfDue();

    InterlockedExchange(&g_inHook, 0);
}

// 5 字节 jmp 的落点。__declspec(naked)：不生成序言，寄存器全由我们管。
// 栈账：进入时 = 原 call 之前的 esp（原 call 被换成 jmp，没 push 返回地址），
// 所以末尾用 push 0x004D942C + ret 补上那个返回地址，等价于原 call 的返回。
#if defined(_M_IX86)
static void __declspec(naked) HookEntry() {
    __asm {
        pushad
        push esi
        call dword ptr [g_pfnThunk]
        add  esp, 4
        popad
        mov  eax, dword ptr [g_retEax]
        push dword ptr [g_resumeAddr]
        ret
    }
}
#endif

static bool InstallSelfHook() {
#if !defined(_M_IX86)
    RawLog("selfhook: 非 x86 构建，跳过（本 DLL 必须是 32 位）");
    return false;
#else
    if (!g_cfg.selfHookEnable) {
        RawLog("selfhook: [selfhook] enable=0，不安装");
        return false;
    }
    if (InterlockedCompareExchange(&g_selfHookInstalled, 1, 0) != 0) return true;
    if (g_cfg.selfHookTarget && !g_hookAdapted) g_hookTarget = g_cfg.selfHookTarget;
    g_pfnThunk = &CrateTickThunk;

    // v0.9.2：若已适配（加壳版），这里用的一定是搜出来的真实地址，不再被 ini 覆盖
    char ubuf[260];
    std::snprintf(ubuf, sizeof(ubuf), "selfhook: 本次安装目标 = 0x%08X（%s）",
                  (unsigned)g_hookTarget,
                  g_hookAdapted ? "由 reloc 搜索得出" : "取自 [selfhook] target");
    RawLog(ubuf);

    const unsigned char want[5] = {0xE8, 0xC4, 0x44, 0x23, 0x00};
    unsigned char cur[5] = {0, 0, 0, 0, 0};
    bool readOk = false;
    __try {
        const unsigned char* src = (const unsigned char*)(std::uintptr_t)g_hookTarget;
        for (int i = 0; i < 5; ++i) cur[i] = src[i];
        readOk = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        readOk = false;
    }

    char buf[460];
    if (!readOk) {
        std::snprintf(buf, sizeof(buf),
                      "selfhook: 读 0x%08X 前 5 字节失败（页不可读），不安装",
                      (unsigned)g_hookTarget);
        RawLog(buf);
        return false;
    }

    const bool isVanilla = BytesEq(cur, want, 5);
    std::snprintf(buf, sizeof(buf),
                  "selfhook: 0x%08X 现场 = %02X %02X %02X %02X %02X（%s）",
                  (unsigned)g_hookTarget, cur[0], cur[1], cur[2], cur[3], cur[4],
                  isVanilla ? "原版 call 0x70D8F0，可以接管"
                            : "不是原版 —— 已被别的插件改过，暂不安装（避免叠加破坏）");
    RawLog(buf);
    if (!isVanilla) return false;

    DWORD oldProt = 0;
    if (!VirtualProtect((void*)(std::uintptr_t)g_hookTarget, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
        std::snprintf(buf, sizeof(buf), "selfhook: VirtualProtect 失败，err=%lu",
                      (unsigned long)GetLastError());
        RawLog(buf);
        return false;
    }

    unsigned char patch[5] = {0xE9, 0, 0, 0, 0};
    // v0.9.17：E9 rel32 只能跳 ±2GB。DLL 若被加载到 0x7F000000 以上，
    // 与 g_hookTarget 的距离会溢出 int32，写下去就是跳到野地址直接崩。
    const std::intptr_t relI =
        (std::intptr_t)(void*)&HookEntry - ((std::intptr_t)g_hookTarget + 5);
    if (relI > (std::intptr_t)2147483647 || relI < -(std::intptr_t)2147483647 - 1) {
        std::snprintf(buf, sizeof(buf),
                      "selfhook: rel32 超范围（%ld 字节），E9 跳不过去，拒绝安装",
                      (long)relI);
        RawLog(buf);
        VirtualProtect((void*)(std::uintptr_t)g_hookTarget, 5, oldProt, &oldProt);
        return false;
    }
    const std::int32_t rel = (std::int32_t)relI;
    const unsigned char* rp = (const unsigned char*)&rel;
    for (int i = 0; i < 4; ++i) patch[1 + i] = rp[i];

    unsigned char* dst = (unsigned char*)(std::uintptr_t)g_hookTarget;
    for (int i = 0; i < 5; ++i) dst[i] = patch[i];

    VirtualProtect((void*)(std::uintptr_t)g_hookTarget, 5, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), (void*)(std::uintptr_t)g_hookTarget, 5);

    const bool ok = BytesEq((const unsigned char*)(std::uintptr_t)g_hookTarget, patch, 5);
    std::snprintf(buf, sizeof(buf),
                  "selfhook: %s —— 0x%08X 现在 = %02X %02X %02X %02X %02X（E9 → HookEntry，rel=0x%X）",
                  ok ? "已安装" : "安装后复验失败", (unsigned)g_hookTarget,
                  patch[0], patch[1], patch[2], patch[3], patch[4], (unsigned)rel);
    RawLog(buf);
    if (!ok) InterlockedExchange(&g_selfHookInstalled, 0);
    return ok;
#endif
}

// v0.9.0：运行时读一遍主模块的节表，回答「map_obj 为什么是 RESERVE」。
// 静态核对发现 0x0087F7E8 落在 .data 的 BSS 段（VSize 0x367BE4 远大于 RawSize 0x6C000），
// 这段在加载时本应由 loader 提交并清零；实测 RESERVE 说明运行时布局与文件不一致。
static void LogSectionProbe() {
    __try {
        const unsigned char* p = (const unsigned char*)GetModuleHandleA(nullptr);
        const std::uint32_t e_lfanew = *(const std::uint32_t*)(p + 0x3C);
        const unsigned char* nt = p + e_lfanew;
        const unsigned short nsec = *(const unsigned short*)(nt + 6);
        const unsigned short optsz = *(const unsigned short*)(nt + 20);
        const unsigned char* opt = nt + 24;
        const std::uint32_t imgBase = *(const std::uint32_t*)(opt + 28);
        const std::uint32_t sizeImg = *(const std::uint32_t*)(opt + 56);
        const unsigned short dllChar = *(const unsigned short*)(opt + 70);

        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "sect: base=0x%08X SizeOfImage=0x%X DllChar=0x%04X（%s）",
                      (unsigned)imgBase, (unsigned)sizeImg, (unsigned)dllChar,
                      (dllChar & 0x40) ? "有 DYNAMIC_BASE" : "无 DYNAMIC_BASE → 不会被重定位");
        RawLog(buf);

        struct Sec {
            char nm[9];
            std::uint32_t va, vs, rs;
        };
        Sec secs[16];
        int n = (int)(nsec > 16 ? 16 : nsec);
        const unsigned char* secoff = opt + optsz;
        for (int i = 0; i < n; ++i) {
            const unsigned char* o = secoff + i * 40;
            // v0.9.13：节名可能含非 ASCII 原始字节（该 exe 是加密壳，节名是乱码），
            // 原样写进日志会混入非法 UTF-8 序列，让编辑器把整个文件当 ANSI → 中文全乱。
            // 这里只保留可打印 ASCII，其余替换为 '.'。
            for (int k = 0; k < 8; ++k) {
                const unsigned char cc = o[k];
                secs[i].nm[k] = (cc >= 0x20 && cc < 0x7F) ? (char)cc : '.';
            }
            secs[i].nm[8] = '\0';
            secs[i].vs = *(const std::uint32_t*)(o + 8);
            secs[i].va = *(const std::uint32_t*)(o + 12);
            secs[i].rs = *(const std::uint32_t*)(o + 16);
            std::snprintf(buf, sizeof(buf), "sect: %s VA=0x%X VSize=0x%X RawSize=0x%X",
                          secs[i].nm, (unsigned)secs[i].va, (unsigned)secs[i].vs,
                          (unsigned)secs[i].rs);
            RawLog(buf);
        }

        std::uint32_t probe[8];
        int pn = 0;
        if (g_cfg.mapObj && pn < 8) probe[pn++] = g_cfg.mapObj;
        if (g_cfg.selectAddr && pn < 8) probe[pn++] = g_cfg.selectAddr;
        for (std::size_t i = 0; i < g_cfg.crateOffCands.size() && pn < 8; ++i)
            probe[pn++] = g_cfg.mapObj + (std::uint32_t)g_cfg.crateOffCands[i];

        for (int i = 0; i < pn; ++i) {
            const std::uint32_t rva = probe[i] - imgBase;
            int hit = -1;
            for (int j = 0; j < n; ++j)
                if (rva >= secs[j].va && rva < secs[j].va + secs[j].vs) {
                    hit = j;
                    break;
                }
            if (hit < 0) {
                std::snprintf(buf, sizeof(buf), "sect: 0x%08X 不在任何节里（RVA 0x%X）",
                              (unsigned)probe[i], (unsigned)rva);
            } else {
                const std::uint32_t rel = rva - secs[hit].va;
                std::snprintf(buf, sizeof(buf), "sect: 0x%08X → %s +0x%X（%s）",
                              (unsigned)probe[i], secs[hit].nm, (unsigned)rel,
                              rel < secs[hit].rs ? "在文件数据内"
                                                 : "超出 RawSize → 属 BSS，文件里没有初始字节");
            }
            RawLog(buf);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        RawLog("sect: 解析主模块节表时出现异常（已吞掉，不影响游戏）");
    }
}

// ============================================================
// DllMain：只写一行日志，别的一概不做
//
// 参考实现连线程都不起 —— 逻辑由 hook 回调驱动，加载器锁里只留一句日志。
// ============================================================

// ============================================================
// 工作线程（v0.3.14 引入，v0.3.15 修正）
//
// 为什么要有它：v0.3.13 实测 DLL 被加载了（日志有 load:），但 .inj 没生效、
// hook 一次都没被调用，日志里连 hb: 都没有 —— 逻辑等于没跑。
// 所以自己起线程按 exec.interval 驱动：hook 装上就走 hook，没装上也能干活。
//
// v0.3.15 修的就是这里引出的「启动不了游戏」：
//   v0.3.14 在 CreateThread 的同时还调了 DisableThreadLibraryCalls，而本 DLL 用
//   /MT 静态 CRT —— 新线程的 CRT 每线程数据要靠 DLL_THREAD_ATTACH 初始化，
//   通知一旦被禁掉，线程里第一次调用 snprintf / std::string / malloc 就可能崩。
//   现在：不调 DisableThreadLibraryCalls，且线程第一句只用纯 Win32。
// ============================================================

#if AUTOCRATE_USE_THREAD

// ============================================================
// v0.3.16：线程专用日志 —— 全程不碰 CRT
//
// 为什么要专门再造一个：v0.3.15 的日志里「工作线程已创建」有了，但 3 秒后的
// thread: 一直不出现。分不清是线程根本没进去、还是进去后崩在 CRT 上。
// 这个函数只用 Win32（OutputDebugStringA / CreateFileA / WriteFile / GetLocalTime），
// 时间戳用 PutU2 手写两位数字 —— 不调 snprintf、不碰 malloc/std::string。
// 线程一进来先调它，只要日志里出现 thread-boot:，就证明线程本身没问题。
// ============================================================

static char* PutU2(char* p, int v) {          // 写两位十进制，避免 snprintf
    *p++ = (char)('0' + (v / 10) % 10);
    *p++ = (char)('0' + v % 10);
    return p;
}

static void RawBootLog(const char* text) {
    OutputDebugStringA("[AutoCrateHook] ");
    OutputDebugStringA(text);
    OutputDebugStringA("\n");

    if (!g_logPath[0]) return;
    HANDLE h = CreateFileA(g_logPath, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[768];
    char* p = line;
    *p++ = '[';
    p = PutU2(p, st.wHour);   *p++ = ':';
    p = PutU2(p, st.wMinute); *p++ = ':';
    p = PutU2(p, st.wSecond); *p++ = ']'; *p++ = ' ';
    for (const char* s = text; *s && p < line + sizeof(line) - 4; ++s) *p++ = *s;
    *p++ = '\r'; *p++ = '\n';

    DWORD written = 0;
    WriteFile(h, line, (DWORD)(p - line), &written, nullptr);
    CloseHandle(h);
}

// v0.8.0：DllMain 里只留「记句柄 + 起线程」，其余全部搬到线程里做。
// 为什么（本轮关键推断）：Syringe 的 FindDLLs 会先「探测式」LoadLibrary 目录里每个
// DLL 来识别插件；DllMain 里做得越重，那一次越可能慢或被判定异常 →
// 该 DLL 不进 Recognized 名单 → 它的 .inj 不被应用 → hook 一次都不调用。
// 参考实现 v29 的 DllMain 只有一行日志，它就能被正常识别并挂钩。
static bool ThreadPrologue() {
    // 1) 先算路径 —— RawLog 依赖 g_logPath，以前这步在 DllMain 里
    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* slash = std::strrchr(exe, '\\');
    if (slash) *(slash + 1) = '\0';
    else exe[0] = '\0';
    std::snprintf(g_logPath, MAX_PATH, "%sAutoCrateHook.log", exe);
    std::snprintf(g_iniPath, MAX_PATH, "%sAutoCrateHook.ini", exe);

    // 2) 命名互斥体判重：跨模块实例共享。第二次加载的线程在这里静默退出，
    //    否则两个线程都跑、日志整份翻倍（v0.7.1 之前的实测现象）。
    static HANDLE s_onceMutex = nullptr;
    s_onceMutex = CreateMutexA(nullptr, FALSE, "Local\\AutoCrateHook_Worker_v1");
    const DWORD onceErr = GetLastError();
    if (!s_onceMutex || onceErr == ERROR_ALREADY_EXISTS) {
        if (s_onceMutex) { CloseHandle(s_onceMutex); s_onceMutex = nullptr; }
        return false;
    }

    // 3) 加载即留痕（原 v0.3.12 的目的不变，只是改在线程里写）
    RawLog("load: AutoCrateHook v0.9.54 已进入 gamemd.exe 进程（纯自读：箱表/选中/单位/坐标全部内置偏移）");
    {
        char buf[MAX_PATH + 32];
        std::snprintf(buf, sizeof(buf), "load: 配置 = %s", g_iniPath);
        RawLog(buf);
        std::snprintf(buf, sizeof(buf), "load: 日志 = %s", g_logPath);
        RawLog(buf);
    }

    // 4) 钉住模块，防 FreeLibrary 把线程的指令页撤走（v0.3.17 的意义）
    {
        HMODULE hSelf = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_PIN,
                               (LPCSTR)g_hinst, &hSelf)) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "pin: 已钉住本模块（base=0x%p），FreeLibrary 不会再卸载它",
                          (void*)hSelf);
            RawLog(buf);
        } else {
            RawLog("pin: 钉住失败 —— 线程仍可能被卸载打断");
        }
    }

    // v0.9.9：先加载配置！
    // 否则后面 AdaptToRelocatedExe / InstallSelfHook 读到的全是 Cfg 结构体默认值
    // （selfHookEnable=true、selfHookScanReloc=true），ini 里的 [selfhook] enable=0 被忽略，
    // 自装 hook 仍会去抢 Syringe 已占住的真实地址 → 重现「我们的 E9 被覆盖」以及随之的崩溃。
    // EnsureInit 有 g_inited 幂等保护，StepIfDue 里再调一次也不会重复加载。
    EnsureInit();

    // 5) 先自报导出表：确认 .inj 里那个名字到底存不存在（hook 装不上的高频原因）
    LogSelfExports();

    // 6) 主模块基址 + 真实代码地址（v0.8.3：判断 exe 是否被重定位）
    LogMainModuleBase();

    // 7) hook 现场：若 Syringe 已应用 .inj，0x4D9427 此刻应已被改写
    LogHookState("thread-start");

    // 8) v0.9.0：先报节布局（回答 map_obj 为何 RESERVE），再自己装 hook。
    // 顺序不能反 —— InstallSelfHook 要先看到现场字节，才能判断该不该接管。
    LogSectionProbe();
    AdaptToRelocatedExe();   // v0.9.1：壳/重定位时全内存找真实 call，并平移所有地址
    InstallSelfHook();
    return true;
}

// 线程主体：这里可以放心用 C++ 对象（std::string 等），
// 但绝不能自己带 __try —— MSVC 下「需要栈展开的函数」不能用 __try（C2712）。
// 所以 __try 放在外面的 WorkerThread 里，本函数只负责干活。
static void ThreadBodyImpl() {
    Sleep(3000);  // 给游戏把箱子链、单位表建起来的时间

    RawLog("thread: 工作线程已启动（出现这行就说明不靠 hook 也在跑）");

    // v0.7.1：3 秒后再看一次 hook 现场。两次一对比就能定性：
    //   attach 时已改写 → Syringe 先装 hook 再跑（正常）
    //   attach 原始、3 秒后改写 → 装上了，但没进过我们的回调（.inj 名字/导出名问题）
    //   两次都原始 → Syringe 根本没应用这条 .inj
    LogHookState("thread+3s");

    for (;;) {
        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) break;
        InterlockedExchange(&g_lastDriver, 1);   // v0.6.3：标记本次由线程驱动
        StepIfDue();   // 内部按 exec.interval 节流，与 hook 共用同一套逻辑（有步进锁互斥）
        Sleep(50);
    }

    RawLog("thread: 工作线程结束");
}

// v0.3.18：签名改成 _beginthreadex 要求的形式（__stdcall + unsigned 返回）。
// 原先是 CreateThread 的 DWORD WINAPI 签名；两者 ABI 一致，这里让签名与
// 实际使用的 _beginthreadex 对齐，避免以后再被问「签名对不对」。
static unsigned __stdcall WorkerThread(void*) {
    // 第一条记录用纯 Win32 写：证明线程真的进来了（不依赖 CRT 初始化成功）
    RawBootLog("thread-boot: 线程已进入，3 秒后开始工作");

    // ★ v0.3.16 关键：线程里的任何异常都在这里被吃掉。
    //   以前线程一崩就带崩整个 gamemd.exe，表现就是「启动不了游戏」。
    //   现在只写一行 thread-crash，线程自己退出，游戏照跑（退回 hook 驱动）。
    __try {
        if (!ThreadPrologue()) return 0;   // v0.8.0：第二个实例的线程在这里静默退出
        ThreadBodyImpl();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        RawBootLog("thread-crash: 线程内出现异常，已捕获并退出（游戏不受影响，之后只靠 hook 驱动）");
    }
    return 0;
}
#endif

// v0.7.1：直接读 0x4D9427 的原始字节，自证 hook 到底装上没有。
// 原版是 E8 C4 44 23 00（call 0x70D8F0，已用静态分析验证）。Syringe 装上后
// 会把它改成 jmp/call 到 trampoline，首字节或目标必然变化。
// 有了这一行，不必再靠 hb: 有没有出现来反推。
static void LogHookState(const char* when) {
    // v0.7.3：先打页状态。实测 ReadProcessMemory 对未提交页会给出全零，
    // 单看字节值会把「地址无效」误读成「hook 被清零」。
    // v0.9.17：查实际 hook 点 g_hookTarget。加壳/平移后真实点会离开 0x4D9427，
    // 写死原地址在重定位场景下永远报「原版 call / 全零」，把排查带偏。
    const std::uint32_t ta = g_hookTarget;
    LogAddrState(when, ta);
    if (ta != 0x004D9427) LogAddrState("hook@vanilla", 0x004D9427);

    unsigned char b[5] = {0};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(std::uintptr_t)ta, b, 5, &got) || got != 5) {
        char nb[200];
        std::snprintf(nb, sizeof(nb),
                      "hookstate: 0x%08X 读取失败 —— 若上一行 State 是 RESERVE/FREE，说明该地址无效",
                      (unsigned)ta);
        RawLog(nb);
        return;
    }
    const bool vanilla = (b[0] == 0xE8 && b[1] == 0xC4 && b[2] == 0x44 && b[3] == 0x23 && b[4] == 0x00);
    const bool allZero = (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0 && b[4] == 0);
    const bool ours = (b[0] == 0xE9);      // v0.9.30：selfhook 写的正是 E9 rel32
    char buf[300];
    std::snprintf(buf, sizeof(buf),
                  "hookstate(%s): 0x%08X = %02X %02X %02X %02X %02X → %s",
                  when, (unsigned)ta, b[0], b[1], b[2], b[3], b[4],
                  vanilla ? "原版 call 0x70D8F0（hook 未装）"
                          : (ours ? "我方 E9 跳转（selfhook 已安装）"
                                  : (allZero ? "全零（看上一行 State，多半是未提交页）"
                                             : "既非原版 E8 也不是 E9 —— 这里不是可 hook 的代码"
                                               "（壳/数据区/别的插件），不要当成装上了")));
    RawLog(buf);
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        // ★ 这里绝不能调 DisableThreadLibraryCalls。
        //   本 DLL 用 /MT 静态 CRT，新线程要靠 DLL_THREAD_ATTACH 初始化 CRT 的
        //   每线程数据；禁掉之后线程里第一次调用 CRT 函数就可能崩，
        //   表现就是「启动不了游戏」（v0.3.14 的坑）。
        OutputDebugStringA("[AutoCrateHook] DLL_PROCESS_ATTACH\n");

        // v0.8.0：DllMain 里只做两件事 —— 记句柄、起线程。
        // 写日志 / PIN 模块 / 命名互斥体判重 / 读 ini 全部搬进 ThreadPrologue。
        //
        // 为什么必须变轻（本轮关键推断）：Syringe 的 FindDLLs 会先「探测式」
        // LoadLibrary 目录里每个 DLL 来识别插件；DllMain 里做得越重（多次写文件、
        // PIN、建内核对象），那次探测越可能慢或被判异常 → 该 DLL 不进 Recognized
        // 名单 → 它的 .inj 不被应用 → hook 一次都不调用。这正是我们十几版
        // 「有 load:、没有 hb:」的形态。参考实现 v29 的 DllMain 只有一行日志，
        // 它就能被正常识别并挂钩（FindDLLs: Recognized DLL: "BoardingDistance.dll"）。
#if AUTOCRATE_USE_THREAD
        if (InterlockedExchange(&g_worker_started, 1) == 0) {
            // v0.9.19：回退到 v0.9.16 的写法 —— 在 DllMain 里直接 _beginthreadex。
            // v0.9.17 改成「CreateThread + BootstrapThread 里再 _beginthreadex」后，
            // 那个用 CreateThread 起的线程在 /MT 静态 CRT 下没有 CRT 每线程数据，
            // 它再调 _beginthreadex（CRT 函数）就会在启动阶段崩 —— 实机表现「游戏启动不了」。
            // 下面这一行自 v0.3.18 起一直在用，是已验证可启动的路径，回退。
            unsigned threadId = 0;
            uintptr_t th = _beginthreadex(nullptr, 0, WorkerThread, nullptr, 0, &threadId);
            if (th) g_thread = (HANDLE)th;
        }
#endif
    } else if (reason == DLL_PROCESS_DETACH) {
        // 卸载时只置标志，绝不在加载器锁里等线程（等锁会挂住游戏退出）。
        // v0.3.17 起本模块已被 PIN，正常流程下这里不会再来；留着是兜底。
        InterlockedExchange(&g_stop, 1);
    }
    return TRUE;
}
