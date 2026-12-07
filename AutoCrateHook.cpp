// AutoCrateHook.cpp  v0.4.1  —  红警2 自动捡宝箱 · Syringe 注入版
// ============================================================
//  ★ 版本标记：v0.4.1
//     第 1 行就是文件名 + 版本号。识别手上这份是不是这一版，看三点：
//       · 第 1 行以 “// AutoCrateHook.cpp  v0.4.1” 开头
//       · 文件大小约 57 KB（v0.3.3 ~ v0.4.0 的文件都比它小）
//       · 日志里会出现 “mouse:” 行（v0.4.0 起才有；v0.4.1 起即使 ini 里
//         没写 mode / [mouse] 段也默认走鼠标，不再被 write=0 挡住）
//     本文件是唯一需要的源文件，不再依赖 AutoCrate_SyringeCompat.h 或 .def。
//
//  v0.4.1 修「鼠标一次都没点」：
//      实机日志（10:31:11）里 `write=0` 出现 16 次、`mouse:` 出现 0 次，
//      原因是两处默认值叠加 ——
//        ① `[exec] mode` 缺省为 "memory"，而游戏目录那份 ini 仍是旧版、
//           没有 mode 也没有 [mouse] 段，于是走内存分支，tank.addr=0 直接返回；
//        ② 鼠标分支当时也受 `write` 这个总开关约束，write=0 就什么都不点。
//      做法：`mode` 缺省改为 "mouse"；鼠标点击改用独立的 `[mouse] enable`
//            （默认开），`write` 从此只管「写内存」那条老路径。
//      于是：即使 ini 是旧的、即使箱子链读不到、即使没填 tank.addr，
//            选中的坦克也会按巡逻方向真的走起来 —— 这正是原本就该有的行为。
//      另加兜底：锚点没标定时暂用「屏幕中心 ↔ 格(anchor_cell_x, anchor_cell_y)」，
//            并在日志里明说「位置可能偏，按 [mouse] 说明标一次即可」。
//
//  v0.4.0 换驱动方式：游戏内命令（右键点击）+ 警戒，不再写游戏内存
//      背景：此前靠「写内存字段 dest_off / mission_off」下发移动，这需要
//      tank.addr 与两个偏移全对；而这两个偏移在这个 exe 里同样没法标定，
//      且写错字段会把单位写进非法状态。
//      新做法（用户提的方案）：
//        ① 玩家在游戏里自己选中那辆坦克（或任意车辆）—— 程序不读它的对象地址；
//        ② 程序每个决策周期先发一次警戒键（默认 G），让坦克保持警戒、遇敌自动反击；
//        ③ 需要去某个箱子时，把「格坐标」换算成屏幕像素，发一次真实右键点击，
//           由游戏自己的寻路与任务系统把坦克开过去，到格后箱子被拾取；
//        ④ 程序看着箱子从链表里消失，就算捡成功 —— 与旧逻辑完全一致。
//      收益：不写游戏内存（崩不了、也不会被判非法状态），少标定两个偏移；
//      代价：要标定一次「格子 → 屏幕」的锚点（[mouse] 段四个值 + tile 尺寸）。
//      半径过滤：读不到坦克位置时自动退化为「全图按坐标顺序捡」，不再依赖 tank.addr。
//
//  v0.3.20 加标定诊断（不改任何行为）：
//      v0.3.19 的 670 行实机日志里，`箱子 0 个` 出现 167/167 次、坦克位置
//      167/167 全「读不到」、`已捡 0`。原因已经明确两半：
//        ① 坦克：[tank] addr = 0x00000000，ReadTankPos 第一行就 return false
//           —— 不是代码错，是 ini 里还没填坦克对象地址；
//        ② 箱链：[game] base = 0x0087F940 是 YR 1.001 的社区值，而日志里
//           next=0 / next 非指针 / 指针槽不可读 三种状态交替出现 → 这个地址
//           大概率不对（换引擎版本、换 MOD、或换局后地址就变了）。
//      做法：新增 [diag] slots，心跳时把每个候选地址的原始 DWORD 打出来；
//            坦克那一行则打出 addr、两处偏移是否可读、以及换算出的格坐标。
//            只是「多看几眼」，不参与决策、不写内存。
//
//  v0.3.19 修「双线程」：
//      v0.3.18 实机日志每行都写两遍，两个 tid（17684 / 14116）同时跑 ——
//      两次 DLL_PROCESS_ATTACH 各建了一个工作线程，PIN 之后两个都活着，
//      于是巡逻指令被重复下达、下达/巡逻计数各算两遍。
//      做法：加一次性标志 g_worker_started，用 InterlockedExchange 抢，
//            只有第一个 ATTACH 能建线程，后来的只写一行「跳过重复创建」。
//      交付包同时精简为 4 个文件（CMakeLists.txt / .cpp / .inj / .ini）。
//
//  v0.3.18 改用 _beginthreadex 创建线程：
//      前三版的实机日志一直是「有 load:、没有 thread-boot:」。
//      CreateThread 不初始化 CRT 的每线程数据，/MT 静态 CRT 下线程可能在
//      真正进入 WorkerThread 之前就崩掉（所以连第一句纯 Win32 日志都留不下）。
//      做法：① 顶部 include <process.h>；
//            ② WorkerThread 签名改成 _beginthreadex 要的
//               `static unsigned __stdcall WorkerThread(void*)`；
//            ③ DllMain 里 CreateThread 换成 _beginthreadex，日志里带上 tid。
//      v0.3.17 的 PIN 模块保留（防 FreeLibrary 撤走线程指令页），两者互补。
//
//  v0.3.17 修「线程一行都没执行」：
//      v0.3.16 实机日志仍是四行 load:，连 thread-boot: 都没有。
//      而 thread-boot: 走的是纯 Win32（RawBootLog），g_logPath 也已经算好，
//      写不出来只可能是「WorkerThread 根本没被执行」——不是执行时崩了。
//      DllMain 里 CreateThread 建好的线程要等 loader lock 释放才真正开始跑；
//      如果这期间 DLL 被 FreeLibrary 探测性卸载，线程启动时指令页已经撤销，
//      结果就是静默消失、顺手把游戏拖崩（v0.3.13 日志里 load: 同秒两遍，
//      就是探测 + 正式各加载一次的证据）。
//      做法：① DllMain 里先用 GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_PIN)
//            把自己钉在进程里，FreeLibrary 只减引用计数、不会真的卸载；
//            ② 日志新增 pin: 一行，钉住成功与否一眼可见；
//            ③ 线程创建后再补一行提示，说明 thread-boot: 缺失意味着什么。
//
//  v0.3.16 修「线程起来了但没跑」：
//      v0.3.15 实机日志只有 load: 四行（含「工作线程已创建」），却始终没有
//      thread: —— 线程进到了函数里，但 3 秒后那条日志没落盘。
//      做法：① 线程第一条日志改用纯 Win32 手写（RawBootLog，不碰 snprintf /
//            malloc / std::string），先把「线程确实进来了」钉死在日志里；
//            ② 线程主体抽成 ThreadBodyImpl，外面用 __try/__except 兜住 ——
//            线程里出任何异常只写一行 thread-crash 然后自己退出，
//            绝不再带崩整个 gamemd.exe；
//            ③ 改正两处过期注释（旧注释把配置名写成 AutoCrate_config.ini）。
//      另外：配置文件只有 AutoCrateHook.ini 生效，日志第二行就是它的实际路径。
//
//  v0.3.15 修「启动不了游戏」：
//      v0.3.14 在 DllMain 里 CreateThread，却仍保留了 DisableThreadLibraryCalls。
//      本 DLL 用 /MT 静态 CRT，新线程要靠 DLL_THREAD_ATTACH 触发 CRT 的每线程
//      数据初始化；一旦禁用这个通知，线程里第一次调用 snprintf / std::string /
//      malloc 就可能直接崩 —— 表现就是游戏起不来。
//      现在：① 去掉 DisableThreadLibraryCalls；② 线程第一句只用纯 Win32；
//            ③ 线程可用 -DAUTOCRATE_USE_THREAD=0 编译期关掉（退回纯 hook 驱动）。
//
//  v0.3.14 起：不依赖 hook 也能工作（hook 装上就走 hook，没装上走工作线程）。
//
//  v0.3.12 起的自带日志：DllMain 一进就写一行，于是
//      · 有 AutoCrateHook.log 且有 “load:” 行 → DLL 确实被加载了
//      · 没有这个文件 → Syringe 根本没加载它（看 syringe.log 的 FindDLLs）
//      · 有 load 但没 “hb:” 行 → DLL 进去了，但 hook 没装上（查 .inj）
//
//  与 v0.3.6 的区别（照参考实现 BoardingDistance 的机制重写）：
//   v0.3.6：靠 .syhks00 段里一条全 0 声明让加载器认作 hook host，
//           再用 CreateThread 起工作线程跑循环。
//   v0.3.7：改用 <DLL名>.inj 文本给出 hook 清单（AutoCrateHook.dll.inj），
//           逻辑挂在 AutoCrate_Tick 回调里，由游戏自己每帧把我们叫起来。
//           没有段、没有握手、没有线程、DllMain 只写一行日志。
//
//  为什么挂 0x004D9427：
//      那里是 `mov ecx,esi / call 0x70D8F0`（5 字节），Mission_Enter 的
//      「没有进入目标」空闲分支，单选框选都走，频率足够当心跳。
//      回调里**原样补调 0x70D8F0**（this = ESI）再把 EAX 放回去，然后跳回
//      0x004D942C —— 与原版逐字节等价，这条 hook 不改变任何游戏行为。
//
//  行为（参数读 DLL 同目录 AutoCrateHook.ini —— 只有这一个配置文件生效）：
//    读箱子链 → 按坦克周围 radius 格筛选 → 按顺序取最近/表头 → 半径内没箱子就巡逻
//    exec.write=0 时只算不动（默认），确认偏移后再打开。
//
//  仅限单机。联机使用属于作弊。
// ============================================================

// 是否用工作线程驱动逻辑。默认 1；若游戏仍起不来，编译时加 -DAUTOCRATE_USE_THREAD=0
// 退回「只靠 hook」的模式（此时必须在游戏目录放好 AutoCrateHook.dll.inj）。
#ifndef AUTOCRATE_USE_THREAD
#  define AUTOCRATE_USE_THREAD 1
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX          // 必须在 windows.h 之前：否则 min/max 宏会破坏 std::min/std::max

#include <windows.h>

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

static volatile LONG g_inited = 0;   // 配置是否已加载
static volatile LONG g_inHook = 0;   // 防重入
static volatile LONG g_stop = 0;     // F10 之后不再干活
static volatile LONG g_paused = 0;   // F9 暂停/继续
static DWORD g_lastStep = 0;         // 上次逻辑步进的时间戳
static volatile LONG g_kick = 0;     // 心跳计数器（BeatOnce 走 InterlockedExchange，必须是 LONG）
static HANDLE g_thread = nullptr;    // 工作线程句柄（v0.3.14：不依赖 hook 也能跑）
static volatile LONG g_worker_started = 0;  // v0.3.19：单实例保护，只允许建一个工作线程

static const int kCellW = 128;       // 地图宽 128 格（cell = y*128 + x）
static const int kLepton = 256;      // 每格 256 lepton

// hook 落点：ini 里可改，默认对应 AutoCrateHook.dll.inj 那一行
static std::uint32_t g_resumeAddr = 0x004D942C;  // 回调结束后跳回的地址
static std::uint32_t g_vanillaCall = 0x0070D8F0; // 被覆盖掉的 call，回调里原样补调

using Pos = std::pair<int, int>;

inline int XyCell(int x, int y) { return y * kCellW + x; }
inline Pos CellXy(int cell) { return Pos(cell % kCellW, cell / kCellW); }
inline int LeptonToCell(std::uint32_t v) { return (int)(v / (std::uint32_t)kLepton); }
inline bool ValidXy(Pos p) {
    return p.first >= 0 && p.first < kCellW && p.second >= 0 && p.second < kCellW;
}

// ============================================================
// 日志：只用 Win32 文件接口，不碰 CRT 的文件流
//
// 参考实现就是这么做的（CreateFileA + WriteFile + 每次开关句柄）：
// 加载器锁、dllmain 阶段都安全，也不需要在 DLL 里持有 FILE* 全局对象。
// ============================================================

static void RawLog(const char* text) {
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
    char line[1024];
    int n = std::snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s\r\n",
                          st.wHour, st.wMinute, st.wSecond, text);
    if (n > 0) {
        DWORD written = 0;
        WriteFile(h, line, (DWORD)n, &written, nullptr);
    }
    CloseHandle(h);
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

static bool SafeWrite32(std::uint32_t addr, std::uint32_t value) {
    if (!addr) return false;
    __try {
        *(volatile std::uint32_t*)(std::uintptr_t)addr = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ============================================================
// 配置：GetPrivateProfileStringA / IntA 读 AutoCrateHook.ini（唯一生效的配置文件）
// ============================================================

enum Metric { kCheb = 0, kManhattan = 1, kEuclid = 2 };
enum CellMode { kPacked = 0, kBytes = 1, kPair = 2 };

struct Cfg {
    // [game] 箱子链
    std::uint32_t base = 0x0087F940;  // 箱子链指针槽（YR 1.001 社区值，务必标定）
    int nextOff = 0;
    int cellOff = 0x10;
    CellMode cellMode = kPacked;
    int nodeSize = 0x100;
    int maxNodes = 512;

    // [diag] 标定辅助（v0.3.20）：候选指针槽列表，心跳时逐槽打印原始 DWORD
    std::vector<std::uint32_t> diagSlots;

    // [tank] 坦克
    std::uint32_t tankAddr = 0;
    int offX = 0x9C;  // 单位坐标 x（lepton）；参考实现验证过的偏移
    int offY = 0xA0;  // 单位坐标 y（lepton）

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
    int destOff = 0;
    int missionOff = 0;
    int mission = 2;
    bool write = false;
    double intervalSec = 0.4;

    // [exec] 执行器模式（v0.4.0；v0.4.1 起缺省就是 mouse）
    std::string execMode = "mouse";    // memory = 写内存字段 / mouse = 右键点击

    // [mouse] 格子 → 屏幕像素的换算（v0.4.0）
    int tileW = 60;                    // 每格宽（像素），YR 等距投影标准 60x30
    int tileH = 30;                    // 每格高（像素）
    int anchorCellX = 0;               // 标定用：已知格的格坐标
    int anchorCellY = 0;
    int anchorScreenX = 0;             // 标定用：该格在屏幕上的像素位置
    int anchorScreenY = 0;
    bool mouseReturnCenter = true;     // 点完把鼠标送回窗口中心，避免贴着边缘滚动画面
    int clickHoldMs = 30;              // 按下到抬起的间隔（毫秒）
    bool mouseEnable = true;           // v0.4.1：鼠标下发的独立开关（不再受 [exec] write 约束）
    bool anchorGuessed = false;        // v0.4.1：锚点是否为兜底默认值

    // [guard] 警戒命令（v0.4.0）
    bool guardEnable = true;           // 是否发警戒键
    int guardKey = 'G';                // 警戒键（虚拟键码，默认 G=0x47）
    bool guardEvery = true;            // true = 每次下发前都发一次；false = 只发一次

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
    c.base = (std::uint32_t)IniNum("game", "base", (long)c.base);
    c.nextOff = (int)IniNum("game", "next_off", c.nextOff);
    c.cellOff = (int)IniNum("game", "cell_off", c.cellOff);
    std::string cm = IniStr("game", "cell_mode", "packed");
    c.cellMode = cm == "bytes" ? kBytes : (cm == "pair" ? kPair : kPacked);
    c.nodeSize = (int)IniNum("game", "node_size", c.nodeSize);
    c.maxNodes = (int)IniNum("game", "max_nodes", c.maxNodes);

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

    c.destOff = (int)IniNum("exec", "dest_off", c.destOff);
    c.missionOff = (int)IniNum("exec", "mission_off", c.missionOff);
    c.mission = (int)IniNum("exec", "mission", c.mission);
    c.write = IniFlag("exec", "write", c.write);
    c.intervalSec = IniDbl("exec", "interval", c.intervalSec);

    // v0.4.0：[exec] mode / [mouse] / [guard]
    {
        std::string m = IniStr("exec", "mode", "memory");
        for (char& ch : m)
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        c.execMode = (m == "mouse") ? "mouse" : "memory";
    }
    c.tileW = (int)IniNum("mouse", "tile_w", c.tileW);
    c.tileH = (int)IniNum("mouse", "tile_h", c.tileH);
    c.anchorCellX = (int)IniNum("mouse", "anchor_cell_x", c.anchorCellX);
    c.anchorCellY = (int)IniNum("mouse", "anchor_cell_y", c.anchorCellY);
    c.anchorScreenX = (int)IniNum("mouse", "anchor_screen_x", c.anchorScreenX);
    c.anchorScreenY = (int)IniNum("mouse", "anchor_screen_y", c.anchorScreenY);
    c.mouseReturnCenter = IniFlag("mouse", "return_center", c.mouseReturnCenter);
    c.clickHoldMs = (int)IniNum("mouse", "click_hold_ms", c.clickHoldMs);
    c.mouseEnable = IniFlag("mouse", "enable", c.mouseEnable);

    // v0.4.1 兜底：ini 是旧版（没有 [mouse] 段）时 anchor_screen 全 0，
    // 先按「屏幕中心 ↔ anchor_cell」猜一个，并明确告知用户位置可能偏。
    if (c.anchorScreenX == 0 && c.anchorScreenY == 0) {
        const int sw = GetSystemMetrics(SM_CXSCREEN);
        const int sh = GetSystemMetrics(SM_CYSCREEN);
        c.anchorScreenX = sw / 2;
        c.anchorScreenY = sh / 2;
        c.anchorGuessed = true;
        Log("mouse: 锚点未标定，暂用「屏幕中心(%d,%d) ↔ 格(%d,%d)」—— 点击位置可能偏，按 ini 的 [mouse] 说明标一次即可",
            c.anchorScreenX, c.anchorScreenY, c.anchorCellX, c.anchorCellY);
    }
    if (c.execMode == "mouse")
        Log("mouse: 下发方式 = 鼠标右键点击（独立开关 enable=%d，不受 [exec] write 影响）；请确保已选中坦克且游戏窗口在前台",
            c.mouseEnable ? 1 : 0);
    c.guardEnable = IniFlag("guard", "enable", c.guardEnable);
    c.guardEvery = IniFlag("guard", "every_time", c.guardEvery);
    {
        const long gk = IniNum("guard", "key", (long)c.guardKey);
        if (gk > 0 && gk < 256) c.guardKey = (int)gk;
    }

    c.resumeAddr = (std::uint32_t)IniNum("hook", "resume_addr", (long)c.resumeAddr);
    c.vanillaCall = (std::uint32_t)IniNum("hook", "vanilla_call", (long)c.vanillaCall);

    c.logPerSec = (int)IniNum("log", "per_sec", c.logPerSec);
    c.maxLogLines = (int)IniNum("log", "max_lines", c.maxLogLines);

    if (c.radius < 0) c.radius = 0;
    if (c.maxNodes < 1) c.maxNodes = 1;
    if (c.intervalSec < 0.05) c.intervalSec = 0.05;
    if (c.logPerSec < 0) c.logPerSec = 0;
    if (c.maxLogLines < 0) c.maxLogLines = 0;
    return true;
}

static Cfg g_cfg;

// ============================================================
// 箱子表（指针槽 → 链表）
// ============================================================

struct Crate {
    std::uint32_t addr = 0;
    int cell = -1;
};

static bool ReadCrates(std::vector<Crate>& out, std::string& reason) {
    out.clear();
    std::uint32_t head = 0;
    if (!SafeRead32(g_cfg.base, &head)) {
        reason = "指针槽不可读";
        return false;
    }
    std::map<std::uint32_t, bool> seen;
    for (int i = 0; i < g_cfg.maxNodes; ++i) {
        if (head == 0) {
            reason = "next=0";
            return true;
        }
        if (head < 0x00010000u || head > 0x7FFEFFFFu) {
            reason = "next 非指针";
            return true;
        }
        if (seen.count(head)) {
            reason = "出现环";
            return true;
        }
        seen[head] = true;

        std::uint32_t cellRaw = 0;
        if (g_cfg.cellMode == kPacked) {
            if (!SafeRead32(head + (std::uint32_t)g_cfg.cellOff, &cellRaw)) {
                reason = "节点不可读";
                return true;
            }
            out.push_back(Crate{head, (int)cellRaw});
        } else if (g_cfg.cellMode == kBytes) {
            if (!SafeRead32(head + (std::uint32_t)g_cfg.cellOff, &cellRaw)) {
                reason = "节点不可读";
                return true;
            }
            out.push_back(Crate{head, XyCell((int)(cellRaw & 0xFF), (int)((cellRaw >> 8) & 0xFF))});
        } else {
            std::uint32_t xr = 0, yr = 0;
            if (!SafeRead32(head + (std::uint32_t)g_cfg.cellOff, &xr) ||
                !SafeRead32(head + (std::uint32_t)g_cfg.cellOff + 4, &yr)) {
                reason = "节点不可读";
                return true;
            }
            out.push_back(Crate{head, XyCell((int)xr, (int)yr)});
        }

        std::uint32_t next = 0;
        if (!SafeRead32(head + (std::uint32_t)g_cfg.nextOff, &next)) {
            reason = "next 不可读";
            return true;
        }
        head = next;
    }
    reason = "达到上限";
    return true;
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
        if (sx > kCellW - 1) sx = kCellW - 1;
        if (sy < 0) sy = 0;
        if (sy > kCellW - 1) sy = kCellW - 1;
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
// 为什么不写内存：写 dest_off / mission_off 需要两个偏移全对，写错就是把单位
// 写进非法状态；而右键点击交给游戏自己的寻路与任务系统，只要求「格 → 屏幕像素」
// 换算对得上。
//
// 换算用 YR 的等距投影：
//     sx = originX + (cx - cy) * tileW/2
//     sy = originY + (cx + cy) * tileH/2
// originX/originY 不需要你去量，由 ini 的一个锚点反推：
//     你告诉它「格 (ax,ay) 在屏幕 (sx,sy)」这两个对应关系即可。
// ============================================================

static void ComputeScreenOrigin(int& ox, int& oy) {
    const int hw = g_cfg.tileW / 2;
    const int hh = g_cfg.tileH / 2;
    ox = g_cfg.anchorScreenX - (g_cfg.anchorCellX - g_cfg.anchorCellY) * hw;
    oy = g_cfg.anchorScreenY - (g_cfg.anchorCellX + g_cfg.anchorCellY) * hh;
}

static bool CellToScreen(Pos p, int& sx, int& sy) {
    if (g_cfg.tileW <= 0 || g_cfg.tileH <= 0) return false;
    int ox = 0, oy = 0;
    ComputeScreenOrigin(ox, oy);
    const int hw = g_cfg.tileW / 2;
    const int hh = g_cfg.tileH / 2;
    sx = ox + (p.first - p.second) * hw;
    sy = oy + (p.first + p.second) * hh;
    return true;
}

static void SendInputMoveTo(int sx, int sy) {
    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw < 2 || sh < 2) return;
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    in.mi.dx = (LONG)((long long)sx * 65535 / (sw - 1));
    in.mi.dy = (LONG)((long long)sy * 65535 / (sh - 1));
    SendInput(1, &in, sizeof(INPUT));
}

static void SendInputClick(bool right, int holdMs) {
    INPUT in[2] = {};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    SendInput(1, &in[0], sizeof(INPUT));
    if (holdMs > 0) Sleep((DWORD)holdMs);
    SendInput(1, &in[1], sizeof(INPUT));
}

static void SendInputKey(int vk) {
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = (WORD)vk;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = (WORD)vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in[0], sizeof(INPUT));
    if (g_cfg.clickHoldMs > 0) Sleep((DWORD)g_cfg.clickHoldMs);
    SendInput(1, &in[1], sizeof(INPUT));
}

// 点完把鼠标送回窗口中心：YR 的视图会随鼠标贴近屏幕边缘而滚动，
// 鼠标停在角落会让下一格的换算整体偏掉。
static int g_winCX = -1, g_winCY = -1;

static void CacheWindowCenter() {
    HWND h = GetForegroundWindow();
    if (!h) return;
    RECT r = {0, 0, 0, 0};
    if (!GetClientRect(h, &r)) return;
    if (r.right <= 0 || r.bottom <= 0) return;
    POINT pt = {r.right / 2, r.bottom / 2};
    if (!ClientToScreen(h, &pt)) return;
    g_winCX = pt.x;
    g_winCY = pt.y;
}

static bool SendMoveByMouse(Pos xy) {
    // v0.4.1：改用独立的 [mouse] enable；不再受 [exec] write 约束。
    // 理由：`write` 的语义是「往游戏内存里写字段」，鼠标点击不属于写内存，
    // 不该被它连带关掉 —— 否则 write=0 时连巡逻都不动，等于什么都没发生。
    if (!g_cfg.mouseEnable) return false;
    if (g_cfg.guardEnable) SendInputKey(g_cfg.guardKey);
    int sx = 0, sy = 0;
    if (!CellToScreen(xy, sx, sy)) return false;
    CacheWindowCenter();
    SendInputMoveTo(sx, sy);
    Sleep(20);
    SendInputClick(true, g_cfg.clickHoldMs);
    Log("mouse: 目标格 %d,%d → 屏幕 %d,%d（已右键点击）", xy.first, xy.second, sx, sy);
    if (g_cfg.mouseReturnCenter && g_winCX > 0 && g_winCY > 0) {
        Sleep(50);
        SendInputMoveTo(g_winCX, g_winCY);
    }
    return true;
}

// ============================================================
// 下发移动（memory = 进程内直接写字段；mouse = 右键点击；write=false 时只看不动）
// ============================================================

static bool SendMove(Pos xy) {
    if (g_cfg.execMode == "mouse") return SendMoveByMouse(xy);
    if (!g_cfg.write) return false;
    if (!g_cfg.tankAddr || !g_cfg.destOff) return false;
    if (!SafeWrite32(g_cfg.tankAddr + (std::uint32_t)g_cfg.destOff,
                     (std::uint32_t)XyCell(xy.first, xy.second)))
        return false;
    if (g_cfg.missionOff)
        SafeWrite32(g_cfg.tankAddr + (std::uint32_t)g_cfg.missionOff, (std::uint32_t)g_cfg.mission);
    return true;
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

static bool ReadTankPos(Pos& out) {
    if (!g_cfg.tankAddr) return false;
    std::uint32_t xr = 0, yr = 0;
    if (!SafeRead32(g_cfg.tankAddr + (std::uint32_t)g_cfg.offX, &xr)) return false;
    if (!SafeRead32(g_cfg.tankAddr + (std::uint32_t)g_cfg.offY, &yr)) return false;
    Pos p(LeptonToCell(xr), LeptonToCell(yr));
    if (!ValidXy(p)) return false;
    out = p;
    return true;
}

static void Tick() {
    const DWORD now = GetTickCount();
    BotState& st = g_bot;

    Pos livePos{0, 0};
    const bool live = ReadTankPos(livePos);
    const Pos pos = live ? livePos : st.lastPos;

    std::vector<Crate> crates;
    std::string reason;
    if (!ReadCrates(crates, reason))
        BeatOnce(&g_kick, "箱子链读取失败：%s（槽 0x%08X）", reason.c_str(), g_cfg.base);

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
            st.blacklist[st.target.addr] = now + (DWORD)(g_cfg.blackTtlSec * 1000);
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
// 初始化（只做一次）：定位目录、读 ini、打印配置
// ============================================================

static void EnsureInit() {
    if (InterlockedCompareExchange(&g_inited, 1, 0) != 0) return;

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
    g_resumeAddr = g_cfg.resumeAddr;
    g_vanillaCall = g_cfg.vanillaCall;

    Log("配置：半径 %d（%s）顺序 %s 巡逻 %s write %s interval %.2fs", g_cfg.radius,
        g_cfg.metric == kCheb ? "chebyshev" : (g_cfg.metric == kManhattan ? "manhattan" : "euclid"),
        g_cfg.order == 0 ? "nearest" : "list", g_cfg.patrolEnable ? "on" : "off",
        g_cfg.write ? "on" : "off(只看不动)", g_cfg.intervalSec);
    Log("箱子槽 0x%08X 坦克 0x%08X 坐标 +0x%X/+0x%X 跳回 0x%08X 补调 0x%08X",
        g_cfg.base, g_cfg.tankAddr, g_cfg.offX, g_cfg.offY, g_resumeAddr, g_vanillaCall);

    if (!g_cfg.tankAddr) Log("注意：tank.addr 还是 0，只做检测不控制；标定后填进 ini 再重启游戏");
    if (!g_cfg.write) Log("注意：exec.write=0，只算不动（先确认偏移正确再开）");
}

// 热键：边沿触发，按住不连发
static bool HotkeyEdge(int vk, bool& prev) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !prev;
    prev = down;
    return edge;
}

static void StepIfDue() {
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

        Log("beat #%d: 箱子 %d 个（%s） 坦克位置 %s 已捡 %d 超时 %d 下达 %d 巡逻 %d", beatNo,
            (int)beatCrates.size(), beatWhy.c_str(),
            havePos ? "读到" : "读不到（tank.addr 或 off_x/off_y 未标定）", g_bot.picked,
            g_bot.timeouts, g_bot.issued, g_bot.patrols);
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
    }
}

// ============================================================
// hook 回调：0x004D9427（mov ecx,esi / call 0x70D8F0）
//
// 顺序严格按原版：先补调 0x70D8F0（this = ESI），再跳回 0x004D942C。
// 我们自己的逻辑插在补调之前跑，不碰 EAX/ECX，也不碰栈。
// ============================================================

typedef bool(__thiscall* UpdateEnterFn)(void* self);

EXPORT_FUNC(AutoCrate_Tick) {
    // 防重入：万一 0x70D8F0 内部又走到这里，直接当透明的一层
    if (InterlockedExchange(&g_inHook, 1) != 0) return (DWORD)g_resumeAddr;

    BeatOnce(&g_kick, "hb: AutoCrate_Tick 首次被调用（0x004D9427）");

    EnsureInit();
    StepIfDue();

    // 原样补调被 jmp 覆盖掉的那条 call
    const std::uintptr_t self = (std::uintptr_t)R->ESI();
    bool ret = false;
    if (g_vanillaCall && self) {
        ret = ((UpdateEnterFn)(std::uintptr_t)g_vanillaCall)((void*)self);
    }
    R->EAX((R->EAX() & 0xFFFFFF00u) | (ret ? 1u : 0u));

    InterlockedExchange(&g_inHook, 0);
    return (DWORD)g_resumeAddr;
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

// 线程主体：这里可以放心用 C++ 对象（std::string 等），
// 但绝不能自己带 __try —— MSVC 下「需要栈展开的函数」不能用 __try（C2712）。
// 所以 __try 放在外面的 WorkerThread 里，本函数只负责干活。
static void ThreadBodyImpl() {
    Sleep(3000);  // 给游戏把箱子链、单位表建起来的时间

    RawLog("thread: 工作线程已启动（出现这行就说明不靠 hook 也在跑）");

    for (;;) {
        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) break;
        StepIfDue();   // 内部按 exec.interval 节流，与 hook 共用同一套逻辑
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
        ThreadBodyImpl();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        RawBootLog("thread-crash: 线程内出现异常，已捕获并退出（游戏不受影响，之后只靠 hook 驱动）");
    }
    return 0;
}
#endif

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        // ★ 这里绝不能调 DisableThreadLibraryCalls。
        //   本 DLL 用 /MT 静态 CRT，新线程要靠 DLL_THREAD_ATTACH 初始化 CRT 的
        //   每线程数据；禁掉之后线程里第一次调用 CRT 函数就可能崩，
        //   表现就是「启动不了游戏」（v0.3.14 的坑）。
        OutputDebugStringA("[AutoCrateHook] DLL_PROCESS_ATTACH\n");

        // ---- 加载即留痕（v0.3.12 起）----
        // 以前日志只在 hook 被调用后才写：一旦 hook 没装上，日志文件根本不会出现，
        // 看起来就是「DLL 没起作用」，分不清是没加载还是加载了没挂钩。
        // 现在 DllMain 一进来就把路径算好、写一行 —— 日志文件存在与否本身就是判据。
        char exe[MAX_PATH] = {0};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        char* slash = std::strrchr(exe, '\\');
        if (slash) {
            *(slash + 1) = '\0';
        } else {
            exe[0] = '\0';
        }
        std::snprintf(g_logPath, MAX_PATH, "%sAutoCrateHook.log", exe);
        std::snprintf(g_iniPath, MAX_PATH, "%sAutoCrateHook.ini", exe);

        RawLog("load: AutoCrateHook v0.4.1 已进入 gamemd.exe 进程（DllMain 已执行）");
        {
            char buf[MAX_PATH + 32];
            std::snprintf(buf, sizeof(buf), "load: 配置 = %s", g_iniPath);
            RawLog(buf);
            std::snprintf(buf, sizeof(buf), "load: 日志 = %s", g_logPath);
            RawLog(buf);
        }

        // ---- v0.3.17：把自己钉在进程里，防止被 FreeLibrary 卸载 ----
        // 为什么要这么做：v0.3.16 的 WorkerThread 第一句就是纯 Win32 的
        // RawBootLog（不碰 CRT，g_logPath 也已算好），可日志里连 thread-boot:
        // 都没有 —— 说明线程函数一行都没执行，而不是执行时崩了。
        // DllMain 里建好的线程要等 loader lock 释放才真正开始跑；如果这期间
        // DLL 被 FreeLibrary 探测性卸掉（v0.3.13 日志里 load: 出现过同秒两遍，
        // 就是探测 + 正式各加载一次），线程启动时指令页已撤销，于是静默消失。
        // PIN 之后引用计数永久 +1，FreeLibrary 不再真正卸载，线程代码始终有效。
        {
            HMODULE hSelf = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_PIN,
                                   (LPCSTR)hinst, &hSelf)) {
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                              "pin: 已钉住本模块（base=0x%p），FreeLibrary 不会再卸载它",
                              (void*)hSelf);
                RawLog(buf);
            } else {
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                              "pin: 钉住失败（err=%lu）—— 线程仍可能被卸载打断",
                              (unsigned long)GetLastError());
                RawLog(buf);
            }
        }

#if AUTOCRATE_USE_THREAD
        // v0.3.18：改用 _beginthreadex，不用 CreateThread。
        // CreateThread 不初始化 CRT 的每线程数据（/MT 静态 CRT 下尤其危险），
        // 线程可能在真正进入 WorkerThread 之前就崩掉 —— 这正是 v0.3.14 ~ v0.3.17
        // 一路「有 load:、没有 thread-boot:」最可能的解释之一。
        // _beginthreadex 会先把这个线程的 CRT 数据准备好，再交给 CreateThread。
        //
        // v0.3.19：加单实例保护。
        // 实机日志里两个 tid（17684 / 14116）同时跑、每行都写两遍 —— 说明两次
        // DLL_PROCESS_ATTACH 各建了一个线程，PIN 之后两个都活着，于是巡逻指令
        // 被重复下达、下达/巡逻计数各算两遍。
        // InterlockedExchange 抢一个一次性标志：只有第一个 ATTACH 能建线程。
        if (InterlockedExchange(&g_worker_started, 1) != 0) {
            RawLog("load: 已有工作线程在跑，跳过重复创建（v0.3.19 单实例保护）");
        } else {
            unsigned threadId = 0;
            uintptr_t th = _beginthreadex(nullptr, 0, WorkerThread, nullptr, 0, &threadId);
            if (th) {
                g_thread = (HANDLE)th;
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                              "load: 工作线程已创建（_beginthreadex, tid=%u），3 秒后开始工作（不依赖 hook）",
                              threadId);
                RawLog(buf);
                RawLog("load: 线程第一句会写 thread-boot:；若始终没有这一行，说明线程没能执行");
            } else {
                RawLog("load: _beginthreadex 失败 —— 只能靠 hook 驱动，请查 .inj 是否生效");
            }
        }
#else
        RawLog("load: 工作线程已按编译开关关闭（AUTOCRATE_USE_THREAD=0），只靠 hook 驱动");
#endif
    } else if (reason == DLL_PROCESS_DETACH) {
        // 卸载时只置标志，绝不在加载器锁里等线程（等锁会挂住游戏退出）。
        // v0.3.17 起本模块已被 PIN，正常流程下这里不会再来；留着是兜底。
        InterlockedExchange(&g_stop, 1);
    }
    return TRUE;
}
