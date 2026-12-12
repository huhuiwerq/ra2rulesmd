// ============================================================================
//  BoxReader.cpp  —— 红警2 尤里的复仇 1.001 箱子坐标读取插件（Syringe 注入）
//  Version : 1.0.6
//  产物     : BoxReader.dll  +  BoxReader.dll.inj（文件名不带版本号；
//             版本号只写在注释与压缩包名里）
//
//  原理：
//    gamemd.exe 在 0x0087F940（绝对虚拟地址）维护一张箱子表，
//    每个箱子占 16 字节，其中
//        第 13 字节（偏移 12）= 箱子所在格子的 X
//        第 15 字节（偏移 14）= 箱子所在格子的 Y
//    表项按顺序排列；遇到开头 DWORD 为 0xFFFFFFFF 即表示后面没有箱子。
//    未进入对局时整张表为 0；失败重开前会保留上一局最后写入的坐标。
//
//  本 DLL 只做只读轮询，不改游戏内存、不挂钩子。
//
//  变更：
//    v1.0.6  【修正编译错误】DelayedWorkerStart 签名从 VOID CALLBACK(PVOID)
//            改为 DWORD WINAPI(PVOID)，与 QueueUserWorkItem 要求的
//            LPTHREAD_START_ROUTINE（DWORD (WINAPI *)(LPVOID)）完全一致。
//            v1.0.5 的 VOID 返回无法转换为 DWORD 返回，MSVC C2664。
//    v1.0.5  worker 所有退出路径只 return 不调 CRT；WriteTextSnapshot 恢复加锁；
//            detach 只 SetEvent + 关句柄不等待；g_attached 用 InterlockedCompareExchange 读。
//    v1.0.4  【已撤销】错误地恢复 worker 退出路径 LogClose、去掉快照写锁。
//    v1.0.3  worker 退出不调 CRT；WriteTextSnapshot 纳入锁；detach 不等待；
//            导出函数加进程/初始化检查；删除 pragma 统一 .def。
//    v1.0.2  DllMain 不再直接 CreateThread，改 QueueUserWorkItem 延迟启动；
//            DLL_PROCESS_DETACH 不再 WaitForSingleObject/LogClose。
//    v1.0.1  DllMain 不做文件/CRT 操作；目标进程检查、熔断开关、SEH、.def 导出。
//    v1.0.0  首版。
// ============================================================================

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

#ifndef BOXREADER_VERSION_STR
#define BOXREADER_VERSION_STR "1.0.6"
#endif

// 结构化异常保护：仅 MSVC 提供 __try/__except；MinGW 下退化为普通执行
#if defined(_MSC_VER)
    #define BOXREADER_TRY     __try
    #define BOXREADER_EXCEPT  __except (EXCEPTION_EXECUTE_HANDLER)
#else
    #define BOXREADER_TRY     if (true)
    #define BOXREADER_EXCEPT  else
#endif

namespace {

// ---------------------------------------------------------------- 常量定义 --
constexpr uintptr_t kImageBase  = 0x00400000u;  // gamemd.exe 默认映像基址（无 ASLR）
constexpr uintptr_t kBoxListVa  = 0x0087F940u;  // 箱子表绝对虚拟地址
constexpr size_t    kEntrySize  = 16;           // 每条表项 16 字节
constexpr size_t    kOffX       = 12;           // 第 13 字节 -> X
constexpr size_t    kOffY       = 14;           // 第 15 字节 -> Y
constexpr size_t    kMaxEntries = 256;          // 安全上限，防止越界扫描
constexpr DWORD     kPollMs     = 250;          // 轮询间隔（毫秒）
constexpr DWORD     kEndMark    = 0xFFFFFFFFu;  // 表项起点为它 -> 表结束

// ---------------------------------------------------------------- 运行状态 --
HMODULE        g_self        = nullptr;
HANDLE         g_stop        = nullptr;   // 通知 worker 退出
HANDLE         g_worker      = nullptr;   // worker 线程句柄（仅用于 detach 关句柄）
HANDLE         g_workerReady = nullptr;   // worker 已启动确认事件
HANDLE         g_logLock     = nullptr;
FILE*          g_log         = nullptr;
volatile LONG  g_attached    = 0;         // 0=未初始化, 1=已 attach, 2=正在 detach
wchar_t        g_dir[MAX_PATH]      = {0};
wchar_t        g_logPath[MAX_PATH]  = {0};
wchar_t        g_txtPath[MAX_PATH]  = {0};
wchar_t        g_killPath[MAX_PATH] = {0};

// ---------------------------------------------------------------- 路径工具 --
void JoinPath(wchar_t* out, size_t cap, const wchar_t* dir, const wchar_t* name) {
    if (cap == 0) return;
    out[0] = L'\0';
    size_t i = 0;
    for (const wchar_t* p = dir; *p && i + 1 < cap; ++p) out[i++] = *p;
    if (i > 0 && out[i - 1] != L'\\' && out[i - 1] != L'/' && i + 1 < cap) out[i++] = L'\\';
    for (const wchar_t* p = name; *p && i + 1 < cap; ++p) out[i++] = *p;
    out[i] = L'\0';
}

// ---------------------------------------------------------------- 日志输出 --
void LogOpen() {
    g_logLock = CreateMutexW(nullptr, FALSE, nullptr);
    JoinPath(g_logPath, MAX_PATH, g_dir, L"BoxReader.log");
    JoinPath(g_txtPath, MAX_PATH, g_dir, L"BoxReader_boxes.txt");
    g_log = _wfopen(g_logPath, L"wb");
    if (g_log) {
        const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
        fwrite(bom, 1, 3, g_log);
        fflush(g_log);
    } else {
        OutputDebugStringW(L"[BoxReader] 无法打开 BoxReader.log，日志与快照将不可用。\n");
    }
}

// 注意：本函数只在 worker 线程内、且进程未进入 detach 时调用。
// worker 的退出路径刻意不调用它（见 Worker 注释），避免 CRT 卸载后 fclose。
void LogClose() {
    if (g_log) {
        fflush(g_log);
        fclose(g_log);
        g_log = nullptr;
    }
    if (g_logLock) {
        CloseHandle(g_logLock);
        g_logLock = nullptr;
    }
}

void Log(const char* fmt, ...) {
    if (!g_log || !g_logLock) return;
    if (WaitForSingleObject(g_logLock, 2000) != WAIT_OBJECT_0) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_log, "[%02u:%02u:%02u.%03u] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);

    ReleaseMutex(g_logLock);
}

// ---------------------------------------------------------------- 环境检查 --
bool IsTargetProcess() {
    wchar_t path[MAX_PATH] = {0};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0) return false;
    const wchar_t* name = path;
    for (const wchar_t* p = path; *p; ++p)
        if (*p == L'\\' || *p == L'/') name = p + 1;
    return _wcsicmp(name, L"gamemd.exe") == 0;
}

bool KillSwitchPresent() {
    if (g_killPath[0] == L'\0') return false;
    FILE* f = _wfopen(g_killPath, L"rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// ---------------------------------------------------------------- 内存校验 --
bool RangeReadable(const void* addr, size_t size) {
    uintptr_t cur = reinterpret_cast<uintptr_t>(addr);
    const uintptr_t end = cur + size;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
        uintptr_t pageEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (pageEnd <= cur) return false;
        cur = pageEnd;
    }
    return true;
}

uintptr_t BoxListAddress() {
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (base == 0) return kBoxListVa;
    return base + (kBoxListVa - kImageBase);
}

// ---------------------------------------------------------------- 快照结构 --
struct Snapshot {
    int     count = 0;
    uint8_t x[kMaxEntries] = {0};
    uint8_t y[kMaxEntries] = {0};
    uint8_t raw[kMaxEntries][kEntrySize] = {{0}};
    bool    inGame = false;
};

// ---------------------------------------------------------------- 扫描表项 --
int ScanTable(Snapshot& s) {
    uintptr_t listAddr = BoxListAddress();
    BYTE entry[kEntrySize];
    s.count = 0;
    s.inGame = false;

    for (size_t i = 0; i < kMaxEntries; ++i) {
        const void* p = reinterpret_cast<const void*>(listAddr + i * kEntrySize);
        if (!RangeReadable(p, kEntrySize)) break;
        std::memcpy(entry, p, kEntrySize);

        DWORD head = 0;
        std::memcpy(&head, entry, sizeof(head));
        if (head == kEndMark) break;

        // 数据格式假设：全零条目视为表结束（未开局时整张表为 0）。
        // 若游戏允许坐标 (0,0) 且其余字段全零的合法箱子，此处会截断扫描。
        bool allZero = true;
        for (size_t b = 0; b < kEntrySize; ++b)
            if (entry[b] != 0) { allZero = false; break; }
        if (allZero) break;

        s.inGame = true;
        s.x[i] = entry[kOffX];
        s.y[i] = entry[kOffY];
        std::memcpy(s.raw[i], entry, kEntrySize);
        ++s.count;
    }
    return s.count;
}

bool SameSnapshot(const Snapshot& a, const Snapshot& b) {
    // count 相等即可保证 inGame 相等（count>0 <=> inGame）
    if (a.count != b.count) return false;
    for (int i = 0; i < a.count; ++i)
        if (std::memcmp(a.raw[i], b.raw[i], kEntrySize) != 0) return false;
    return true;
}

// 写文本快照：与日志共用 g_logLock，避免并发 _wfopen 截断同一文件。
// 注意：Log() 内部是"加锁-写-解锁"的完整区间，返回时已解锁，
// 因此 DumpSnapshot 中先 Log 再 WriteTextSnapshot 是两次独立加锁，不构成递归锁。
void WriteTextSnapshot(const Snapshot& s) {
    if (g_logLock) {
        if (WaitForSingleObject(g_logLock, 2000) != WAIT_OBJECT_0) return;
    }
    FILE* f = _wfopen(g_txtPath, L"wb");
    if (f) {
        fprintf(f, "count=%d\n", s.count);
        for (int i = 0; i < s.count; ++i)
            fprintf(f, "%d %u %u\n", i, static_cast<unsigned>(s.x[i]),
                    static_cast<unsigned>(s.y[i]));
        fclose(f);
    }
    if (g_logLock) ReleaseMutex(g_logLock);
}

void DumpSnapshot(const Snapshot& s) {
    Log("---- 箱子表刷新：共 %d 个 ----", s.count);
    for (int i = 0; i < s.count; ++i) {
        char hex[64];
        std::snprintf(hex, sizeof(hex), "%02X %02X %02X %02X %02X %02X %02X %02X "
                                        "%02X %02X %02X %02X %02X %02X %02X %02X",
                      s.raw[i][0],  s.raw[i][1],  s.raw[i][2],  s.raw[i][3],
                      s.raw[i][4],  s.raw[i][5],  s.raw[i][6],  s.raw[i][7],
                      s.raw[i][8],  s.raw[i][9],  s.raw[i][10], s.raw[i][11],
                      s.raw[i][12], s.raw[i][13], s.raw[i][14], s.raw[i][15]);
        Log("[%2d] X=%-3u Y=%-3u  raw: %s", i,
            static_cast<unsigned>(s.x[i]), static_cast<unsigned>(s.y[i]), hex);
    }
    WriteTextSnapshot(s);
}

// ---------------------------------------------------------------- 轮询线程 --
// ★ 退出原则：本线程的【所有】退出路径都只 return 0，不调用 Log()/LogClose()。
//   原因：detach 时主线程只 SetEvent 不等待，worker 可能在本线程被唤醒时
//   进程已进入退出阶段、CRT 即将/已经卸载，此时任何 CRT 调用（fprintf/fclose）
//   都可能崩溃。日志数据已由 Log() 内 fflush 落盘，文件句柄由 OS 回收，不丢数据。
DWORD WINAPI Worker(LPVOID) {
    if (!IsTargetProcess()) {
        if (g_workerReady) SetEvent(g_workerReady);
        return 0;  // 不调 CRT
    }

    LogOpen();
    if (g_workerReady) SetEvent(g_workerReady);

    Sleep(500);  // 给引擎初始化让路

    Log("==================================================");
    Log("BoxReader v%s 已注入，PID=%u，箱子表地址 0x%08X",
        BOXREADER_VERSION_STR, static_cast<unsigned>(GetCurrentProcessId()),
        static_cast<unsigned>(BoxListAddress()));
    Log("日志目录：%ls", g_dir);

    if (KillSwitchPresent()) {
        // 熔断为单向设计：本次会话内一旦检测到即永久空转。
        Log("检测到 BoxReader.disable：进入空转模式，不读取、不写快照。");
        while (WaitForSingleObject(g_stop, 1000) == WAIT_TIMEOUT) { }
        return 0;  // 不调 LogClose
    }

    Snapshot prev, cur;
    bool first = true;

    for (;;) {
        if (WaitForSingleObject(g_stop, kPollMs) != WAIT_TIMEOUT) break;

        bool crashed = false;
        BOXREADER_TRY { ScanTable(cur); }
        BOXREADER_EXCEPT { crashed = true; }

        if (crashed) {
            Log("读取箱子表触发异常，已捕获，1 秒后重试");
            Sleep(1000);
            continue;
        }

        if (!cur.inGame) {
            if (first || prev.inGame) {
                Log("当前未进入对局（箱子表全为 0），等待开局……");
                WriteTextSnapshot(cur);
            }
            prev = cur; first = false;
            continue;
        }

        if (first || !SameSnapshot(cur, prev)) DumpSnapshot(cur);
        prev = cur; first = false;
    }

    // 正常退出（收到 g_stop）：同样不调 Log/LogClose，只 return。
    return 0;
}

// ---------------------------------------------------------------- 延迟启动 --
// 用 QueueUserWorkItem 在 loader 锁释放后起真正的 worker 线程，
// 避免 DllMain 内直接 CreateThread 导致 loader 锁死锁。
//
// 签名必须与 LPTHREAD_START_ROUTINE 完全一致：
//     typedef DWORD (WINAPI *LPTHREAD_START_ROUTINE)(LPVOID lpThreadParameter);
// 即：返回 DWORD、调用约定 WINAPI(__stdcall)、参数 LPVOID。
// v1.0.5 及更早版本误写为 VOID CALLBACK(PVOID)，返回类型不匹配导致 C2664。
DWORD WINAPI DelayedWorkerStart(PVOID) {
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    // CreateThread 失败时兜底置事件，避免 detach 端无谓等待
    if (!g_worker && g_workerReady) SetEvent(g_workerReady);
    return 0;
}

}  // namespace

// ---------------------------------------------------------------- 对外接口 --
// 导出统一使用 BoxReader.def 中的无修饰名（见 .def 文件）。
// 若构建系统不便用 .def，可启用下面两行并删除 .def；不要同时启用。
// #pragma comment(linker, "/EXPORT:BoxReader_Scan=_BoxReader_Scan@8")
// #pragma comment(linker, "/EXPORT:BoxReader_BoxListAddress=_BoxReader_BoxListAddress@0")

extern "C" __declspec(dllexport) int __stdcall BoxReader_Scan(int* outXY, int maxBoxes) {
    // g_attached == 1 才允许；用 InterlockedCompareExchange 保证读取语义明确
    if (InterlockedCompareExchange(&g_attached, 1, 1) != 1) return 0;
    if (!IsTargetProcess()) return 0;

    Snapshot s;
    int n = 0;
    BOXREADER_TRY {
        ScanTable(s);
        n = s.count;
    } BOXREADER_EXCEPT { n = 0; }

    if (maxBoxes >= 0 && n > maxBoxes) n = maxBoxes;
    if (outXY) {
        for (int i = 0; i < n; ++i) {
            outXY[i * 2 + 0] = static_cast<int>(s.x[i]);
            outXY[i * 2 + 1] = static_cast<int>(s.y[i]);
        }
    }
    return n;
}

extern "C" __declspec(dllexport) uintptr_t __stdcall BoxReader_BoxListAddress() {
    return BoxListAddress();
}

// ---------------------------------------------------------------- 入口点 ----
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);

        DWORD n = GetModuleFileNameW(hModule, g_dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) {
            g_dir[0] = L'.'; g_dir[1] = L'\0';
        } else {
            for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
                if (g_dir[i] == L'\\' || g_dir[i] == L'/') { g_dir[i] = L'\0'; break; }
            }
        }
        JoinPath(g_killPath, MAX_PATH, g_dir, L"BoxReader.disable");

        g_stop        = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_workerReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        InterlockedExchange(&g_attached, 1);

        QueueUserWorkItem(DelayedWorkerStart, nullptr, WT_EXECUTEDEFAULT);
        return TRUE;
    }

    case DLL_PROCESS_DETACH: {
        // ★ 核心原则：detach 只发信号 + 关句柄，不等待、不调 CRT。
        //   原因：loader 锁 + CRT 可能已卸载；worker 的退出路径已保证不调 CRT。
        InterlockedExchange(&g_attached, 2);
        if (g_stop) SetEvent(g_stop);

        // 不 WaitForSingleObject(g_worker) —— 避免 loader 锁死锁
        // 不 LogClose() —— 避免 CRT 已卸载崩溃
        // worker 可能仍在跑，但其退出路径不调 CRT，安全。
        // 句柄由 OS 在进程退出时回收；DLL 动态卸载场景下 worker 可能短暂泄漏，
        // 这是注入型插件的可接受折衷。
        if (g_worker)      { CloseHandle(g_worker);      g_worker = nullptr; }
        if (g_stop)        { CloseHandle(g_stop);        g_stop = nullptr; }
        if (g_workerReady) { CloseHandle(g_workerReady); g_workerReady = nullptr; }
        return TRUE;
    }

    default:
        return TRUE;
    }
}
