// ============================================================================
//  BoxReader.dll  —— 红警2 尤里的复仇 1.001 箱子坐标读取插件（Syringe 注入）
//
//  原理：
//    gamemd.exe 在 0x0087F940（绝对虚拟地址）维护一张箱子表，
//    每个箱子占 16 字节，其中
//        第 13 字节（偏移 12）= 箱子所在格子的 X
//        第 15 字节（偏移 14）= 箱子所在格子的 Y
//    表项按顺序排列；遇到开头 DWORD 为 0xFFFFFFFF 即表示后面没有箱子。
//    未进入对局时整张表为 0；失败重开前会保留上一局最后写入的坐标。
//
//  本 DLL 只做只读轮询，不改游戏内存、不挂钩子，安全（不会破坏存档/对象）。
//
//  构建：见 CMakeLists.txt；GitHub Actions 见 .github/workflows/build.yml
// ============================================================================

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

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
wchar_t  g_dir[MAX_PATH]  = {0};
wchar_t  g_logPath[MAX_PATH] = {0};
wchar_t  g_txtPath[MAX_PATH] = {0};

// ---------------------------------------------------------------- 快照结构 --
struct Snapshot {
    int     count = 0;
    uint8_t x[kMaxEntries] = {0};
    uint8_t y[kMaxEntries] = {0};
    uint8_t raw[kMaxEntries][kEntrySize] = {{0}};
    bool    inGame = false;   // 是否读到过有效表项
};

// ---------------------------------------------------------------- 日志输出 --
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

// ---------------------------------------------------------------- 扫描表项 --
// 返回读到的有效箱子数；-1 表示当前不可读（未进入对局 / 地址尚未初始化）。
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

// 把当前快照写成便宜被其他工具读取的文本：每行 "序号 X Y"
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
    Log("BoxReader 已注入，目标进程 PID=%u，箱子表地址 0x%08X",
        static_cast<unsigned>(GetCurrentProcessId()),
        static_cast<unsigned>(BoxListAddress()));

    Snapshot prev;
    Snapshot cur;
    bool first = true;

    for (;;) {
        if (WaitForSingleObject(g_stop, kPollMs) != WAIT_TIMEOUT) break;

        const int n = ScanTable(cur);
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
    return 0;
}

// ---------------------------------------------------------------- 对外接口 --
// 供外部程序（启动器等）直接查询，避免再写一套内存读取：
//   返回值为箱子数量；outXY 按 [x0,y0,x1,y1,...] 写入，最多 maxBoxes 个。
extern "C" __declspec(dllexport) int __stdcall BoxReader_Scan(int* outXY, int maxBoxes) {
    Snapshot s;
    if (ScanTable(s) < 0) return 0;
    int n = s.count;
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

}  // namespace

// ---------------------------------------------------------------- 入口点 ----
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);

        // 日志写在 DLL 所在目录（即游戏根目录）
        DWORD n = GetModuleFileNameW(hModule, g_dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) {
            g_dir[0] = L'.';
            g_dir[1] = L'\0';
        } else {
            for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
                if (g_dir[i] == L'\\' || g_dir[i] == L'/') { g_dir[i] = L'\0'; break; }
            }
        }

        LogOpen();
        Log("==================================================");
        Log("BoxReader.dll v1.0  DllMain: DLL_PROCESS_ATTACH");
        Log("");
        Log("注意：Syringe 是在 gamemd.exe 入口点暂停后调用 LoadLibraryA 加载本 DLL，");
        Log("      因此 DllMain 运行在游戏主线程上——不要在这里做任何耗时操作。");

        g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_stop) return FALSE;

        g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (!g_worker) {
            CloseHandle(g_stop);
            g_stop = nullptr;
            return FALSE;
        }
        return TRUE;
    }

    case DLL_PROCESS_DETACH: {
        if (g_stop) SetEvent(g_stop);
        if (g_worker) {
            WaitForSingleObject(g_worker, 3000);
            CloseHandle(g_worker);
            g_worker = nullptr;
        }
        if (g_stop) {
            CloseHandle(g_stop);
            g_stop = nullptr;
        }
        Log("BoxReader.dll 已卸载。");
        LogClose();
        return TRUE;
    }

    default:
        return TRUE;
    }
}
