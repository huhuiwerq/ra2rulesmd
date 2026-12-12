// ============================================================================
//  BoxReader.cpp  —— 红警2 尤里的复仇 1.001 箱子坐标读取插件（Syringe 注入）
//  Version : 1.0.2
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
//    v1.0.2  增加 SyringeHandshake 导出（与 Ares 同款的握手，让 Syringe 认这个 DLL）；
//            配套 .inj 改为 0 字节空文件——Syringe 注入由 .inj 驱动，注释文本会让
//            钩子清单解析失败并中止启动。
//    v1.0.1  DllMain 不再做任何文件/CRT 操作（避开加载器锁风险）；增加目标进程名
//            检查、BoxReader.disable 熔断开关、SEH 保护读取；导出函数移出匿名命名
//            空间；产物文件名去掉版本号（版本只在注释与压缩包名里）。
//    v1.0.0  首版，读取 0x0087F940 箱子表并输出坐标。
// ============================================================================

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

// 版本号：构建时由 CMakeLists.txt 的 BOXREADER_VERSION 注入，单独编译时用下面的默认值
#ifndef BOXREADER_VERSION_STR
#define BOXREADER_VERSION_STR "1.0.2"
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
HMODULE  g_self    = nullptr;
HANDLE   g_stop    = nullptr;
HANDLE   g_worker  = nullptr;
HANDLE   g_logLock = nullptr;
FILE*    g_log     = nullptr;
wchar_t  g_dir[MAX_PATH]      = {0};
wchar_t  g_logPath[MAX_PATH]  = {0};
wchar_t  g_txtPath[MAX_PATH]  = {0};
wchar_t  g_killPath[MAX_PATH] = {0};

// ---------------------------------------------------------------- 路径工具 --
// 拼接 "目录\\文件名"，超长时安全截断，不依赖 _snwprintf_s
void JoinPath(wchar_t* out, size_t cap, const wchar_t* dir, const wchar_t* name) {
    if (cap == 0) return;
    out[0] = L'\0';
    size_t i = 0;
    for (const wchar_t* p = dir; *p && i + 1 < cap; ++p) out[i++] = *p;
    if (i + 1 < cap) out[i++] = L'\\';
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
        const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };  // UTF-8 BOM，便于记事本识别中文
        fwrite(bom, 1, 3, g_log);
        fflush(g_log);
    }
}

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
    if (!g_log) return;
    if (g_logLock) WaitForSingleObject(g_logLock, 2000);

    SYSTEMTIME st;
    GetLocalTime(&st);
    if (g_log) {
        fprintf(g_log, "[%02u:%02u:%02u.%03u] ",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fputc('\n', g_log);
        fflush(g_log);
    }

    if (g_logLock) ReleaseMutex(g_logLock);
}

// ---------------------------------------------------------------- 环境检查 --
// 只在 gamemd.exe 里干活：被别的主机进程误加载时直接不启动线程
bool IsTargetProcess() {
    wchar_t path[MAX_PATH] = {0};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0) return false;

    const wchar_t* name = path;
    for (const wchar_t* p = path; *p; ++p) {
        if (*p == L'\\' || *p == L'/') name = p + 1;
    }
    return _wcsicmp(name, L"gamemd.exe") == 0;
}

// 熔断开关：游戏目录下存在 BoxReader.disable 时，DLL 加载但什么都不做
bool KillSwitchPresent() {
    if (g_killPath[0] == L'\0') return false;
    FILE* f = _wfopen(g_killPath, L"rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// ---------------------------------------------------------------- 内存校验 --
// 读取前逐页确认目标区间已提交且可读，避免读到未映射页导致游戏崩溃。
bool RangeReadable(const void* addr, size_t size) {
    uintptr_t cur = reinterpret_cast<uintptr_t>(addr);
    const uintptr_t end = cur + size;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
        const uintptr_t pageEnd =
            reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (pageEnd <= cur) return false;
        cur = pageEnd;
    }
    return true;
}

uintptr_t BoxListAddress() {
    // gamemd.exe 不启用 ASLR，基址恒为 0x400000；
    // 这里仍按实际模块基址换算，万一被重定位也能对上。
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (base == 0) return kBoxListVa;
    return base + (kBoxListVa - kImageBase);
}

// ---------------------------------------------------------------- 快照结构 --
struct Snapshot {
    int     count = 0;
    uint8_t x[kMaxEntries] = {0};
    uint8_t y[kMaxEntries] = {0};
    uint8_t raw[kMaxEntries][kEntrySize] = {{0}};
    bool    inGame = false;   // 是否读到过有效表项
};

// ---------------------------------------------------------------- 扫描表项 --
// 返回读到的有效箱子数；0 表示当前没有箱子（未开局 / 表为空）。
int ScanTable(Snapshot& s) {
    const uintptr_t listAddr = BoxListAddress();
    BYTE entry[kEntrySize];

    s.count  = 0;
    s.inGame = false;

    for (size_t i = 0; i < kMaxEntries; ++i) {
        const void* p = reinterpret_cast<const void*>(listAddr + i * kEntrySize);
        if (!RangeReadable(p, kEntrySize)) break;
        std::memcpy(entry, p, kEntrySize);

        DWORD head = 0;
        std::memcpy(&head, entry, sizeof(head));
        if (head == kEndMark) break;                    // 截至标记

        bool allZero = true;
        for (size_t b = 0; b < kEntrySize; ++b) {
            if (entry[b] != 0) { allZero = false; break; }
        }
        if (allZero) break;                             // 未开局：整表为 0

        s.inGame = true;
        s.x[i] = entry[kOffX];
        s.y[i] = entry[kOffY];
        std::memcpy(s.raw[i], entry, kEntrySize);
        ++s.count;
    }
    return s.count;
}

bool SameSnapshot(const Snapshot& a, const Snapshot& b) {
    if (a.count != b.count) return false;
    if (a.inGame != b.inGame) return false;
    for (int i = 0; i < a.count; ++i) {
        if (std::memcmp(a.raw[i], b.raw[i], kEntrySize) != 0) return false;
    }
    return true;
}

// 把当前快照写成便于其他工具读取的文本：每行 "序号 X Y"
void WriteTextSnapshot(const Snapshot& s) {
    FILE* f = _wfopen(g_txtPath, L"wb");
    if (!f) return;
    fprintf(f, "count=%d\n", s.count);
    for (int i = 0; i < s.count; ++i) {
        fprintf(f, "%d %u %u\n", i, static_cast<unsigned>(s.x[i]),
                static_cast<unsigned>(s.y[i]));
    }
    fclose(f);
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
DWORD WINAPI Worker(LPVOID) {
    // 先把脚步放慢：Syringe 是在入口点注入的，给引擎自己初始化让路
    Sleep(500);

    if (!IsTargetProcess()) {
        return 0;   // 不是 gamemd.exe（被别的宿主进程加载），什么都不做
    }

    LogOpen();
    Log("==================================================");
    Log("BoxReader v%s 已注入，目标进程 PID=%u，箱子表地址 0x%08X",
        BOXREADER_VERSION_STR,
        static_cast<unsigned>(GetCurrentProcessId()),
        static_cast<unsigned>(BoxListAddress()));
    Log("日志目录：%ls", g_dir);

    if (KillSwitchPresent()) {
        Log("检测到 BoxReader.disable：进入空转模式，不读取、不写快照。");
        while (WaitForSingleObject(g_stop, 1000) == WAIT_TIMEOUT) { }
        LogClose();
        return 0;
    }

    Snapshot prev;
    Snapshot cur;
    bool first = true;

    for (;;) {
        if (WaitForSingleObject(g_stop, kPollMs) != WAIT_TIMEOUT) break;

        bool crashed = false;
        int n = 0;
        BOXREADER_TRY {
            n = ScanTable(cur);
        }
        BOXREADER_EXCEPT {
            crashed = true;
        }
        if (crashed) {
            Log("读取箱子表触发异常，已捕获，1 秒后重试");
            Sleep(1000);
            continue;
        }
        if (n < 0) continue;

        if (!cur.inGame) {
            if (first || prev.inGame) {
                Log("当前未进入对局（箱子表全为 0），等待开局……");
                WriteTextSnapshot(cur);
            }
            prev = cur;
            first = false;
            continue;
        }

        if (first || !SameSnapshot(cur, prev)) {
            DumpSnapshot(cur);
        }
        prev = cur;
        first = false;
    }

    Log("BoxReader 轮询线程退出。");
    LogClose();
    return 0;
}

}  // namespace

// ---------------------------------------------------------------- 对外接口 --
// 放在匿名命名空间之外，避免 dllexport 与内部链接混用带来的链接隐患。
// 供外部程序（启动器等）直接查询，省得再写一套内存读取：
//   返回值为箱子数量；outXY 按 [x0,y0,x1,y1,...] 写入，最多 maxBoxes 个。
extern "C" __declspec(dllexport) int __stdcall BoxReader_Scan(int* outXY, int maxBoxes) {
    Snapshot s;
    int n = 0;
    BOXREADER_TRY {
        ScanTable(s);
        n = s.count;
    }
    BOXREADER_EXCEPT {
        n = 0;
    }
    if (maxBoxes >= 0 && n > maxBoxes) n = maxBoxes;
    if (outXY) {
        for (int i = 0; i < n; ++i) {
            outXY[i * 2 + 0] = static_cast<int>(s.x[i]);
            outXY[i * 2 + 1] = static_cast<int>(s.y[i]);
        }
    }
    return n;
}

extern "C" __declspec(dllexport) unsigned __stdcall BoxReader_BoxListAddress() {
    return static_cast<unsigned>(BoxListAddress());
}

// ---------------------------------------------------------------- 握手 ------
// Syringe 在 FindDLLs 阶段会对候选 DLL 调用 SyringeHandshake（Ares 就是靠它回答
// "Found Yuri's Revenge 1.001 (modified). Applying Ares 3.0."）。这里按同样的
// 结构实现一个“无钩子只读插件”的握手：返回 S_OK(0) 表示允许加载，num_hooks 置 0。
struct SyringeHandshakeInfo {
    int          cbSize;
    int          num_hooks;
    unsigned int checksum;
    DWORD        exeFilesize;
    DWORD        exeTimestamp;
    unsigned int exeCRC;
    int          cchMessage;
    char*        Message;
};

extern "C" __declspec(dllexport) long __cdecl SyringeHandshake(SyringeHandshakeInfo* pInfo) {
    if (!pInfo) return -1;                       // E_FAIL
    if (pInfo->Message && pInfo->cchMessage > 0) {
        const char* msg = "BoxReader " BOXREADER_VERSION_STR ": crate reader, 0 hooks.";
        int i = 0;
        while (msg[i] && i < pInfo->cchMessage - 1) { pInfo->Message[i] = msg[i]; ++i; }
        pInfo->Message[i] = '\0';
        pInfo->cchMessage = i;
    }
    pInfo->num_hooks = 0;                        // 本 DLL 不挂钩子
    return 0;                                    // S_OK
}

// ---------------------------------------------------------------- 入口点 ----
// DllMain 只做三件事：记下自身模块、建事件、起线程。
// 不打开文件、不做格式化输出、不读游戏内存 —— 这些都搬到线程里，
// 避免在加载器锁内碰 CRT/内核，把“注入即崩”的风险压到最低。
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);

        // 只用 kernel32 取一下自身目录，供线程之后拼日志路径
        DWORD n = GetModuleFileNameW(hModule, g_dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) {
            g_dir[0] = L'.';
            g_dir[1] = L'\0';
        } else {
            for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
                if (g_dir[i] == L'\\' || g_dir[i] == L'/') { g_dir[i] = L'\0'; break; }
            }
        }
        JoinPath(g_killPath, MAX_PATH, g_dir, L"BoxReader.disable");

        g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_stop) return TRUE;   // 建事件失败也不让游戏加载失败，只是不工作

        g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (!g_worker) {
            CloseHandle(g_stop);
            g_stop = nullptr;
            return TRUE;
        }
        return TRUE;
    }

    case DLL_PROCESS_DETACH: {
        // 退出路径同样在加载器锁内：只做信号与收尾，不写日志正文
        if (g_stop) SetEvent(g_stop);
        if (g_worker) {
            WaitForSingleObject(g_worker, 3000);
            CloseHandle(g_worker);
            g_worker = nullptr;
        }
        LogClose();
        if (g_stop) {
            CloseHandle(g_stop);
            g_stop = nullptr;
        }
        return TRUE;
    }

    default:
        return TRUE;
    }
}
