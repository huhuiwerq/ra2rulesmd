// ===========================================================================
//  BoardingDistance.cpp  (v3, 诊断版)
//  ---------------------------------------------------------------------------
//  v2 的现象：Syringe 日志里能看到 `Recognized DLL: "BoardingDistance.dll"`，
//  但 BoardingDistance.log 从头到尾不存在。说明 hook 一次都没被调用。
//
//  可能只剩三种：
//    A. DLL 根本没被 LoadLibrary（Syringe 只"识别"了文件名）
//    B. DLL 加载了，但 .inj 里的 hook 条目被 Syringe 静默丢弃（hook 没写进去）
//    C. hook 写进去了，但 0x51A3C6 在你玩的那条路径里没被调用
//
//  v3 不猜，直接把这三种情况分开：
//    · DllMain 一进来就用 CreateFile 写一行 `load:`          → 有它说明是 A 之外
//    · 起一个线程，4 秒后读 0x51A3C6 的首字节并写 `probe:`    → E9 表示已挂，0F 表示没挂
//    · 主 hook 每次命中都写 `hit:`（限流 200 条）              → 有它说明 C 之外
//
//  日志用 CreateFileA/WriteFile 直接写，不依赖 ini、不依赖 CRT 的 fopen。
//
//  功能逻辑与 v2 相同：0x51A3C6 的 jne 放宽为"格数差 ≤ MaxCells"。
// ===========================================================================

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <YRPP.h>
#include <Syringe.h>

// ---------------------------------------------------------------------------
// 地址（本机 gamemd.exe 反汇编确认）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kProbeAddr       = 0x0051A3C6; // jne rel32 起始，hook 后应为 E9
static constexpr uintptr_t kResumeSameCell  = 0x0051A3DA; // 当作同格，继续 QueryCanEnter
static constexpr uintptr_t kResumeGoMission = 0x0051A4BF; // 原版：去走路

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------
struct Config {
    bool  Enabled  = true;
    int   MaxCells = 2;
    int   Verbose  = 1;
    char  IniPath[MAX_PATH] = {};
};
static Config g_cfg;
static bool   g_inited = false;
static int    g_hitLines = 0;

// ---------------------------------------------------------------------------
// 裸写日志：不依赖 ini / CRT 文件流，DllMain 里也能用
// ---------------------------------------------------------------------------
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
    char buf[400];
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

    Log("init v3: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 诊断线程：4 秒后看 hook 有没有被写进来
// ---------------------------------------------------------------------------
static DWORD WINAPI DiagThread(LPVOID) {
    Sleep(4000);
    const BYTE b = *reinterpret_cast<const BYTE*>(kProbeAddr);
    char buf[200];
    const char* verdict =
        (b == 0xE9) ? "已挂 (jmp)" :
        (b == 0x0F) ? "未挂 (仍是 jne 0F 85)" : "未知字节";
    snprintf(buf, sizeof(buf), "probe: byte@0051A3C6=0x%02X -> %s", b, verdict);
    RawLog(buf);
    return 0;
}

// ---------------------------------------------------------------------------
// 唯一 hook：0x51A3C6 的 jne 0x51A4BF（6 字节）
//   进入时 EAX = 步兵 CellStruct*，EBX = 载具 CellStruct*
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnCanEnter)
{
    EnsureInit();

    const short* pMy = reinterpret_cast<const short*>(R->EAX());
    const short* pTg = reinterpret_cast<const short*>(R->EBX());
    if (!pMy || !pTg) return kResumeGoMission;

    int dx = pMy[0] - pTg[0]; if (dx < 0) dx = -dx;
    int dy = pMy[1] - pTg[1]; if (dy < 0) dy = -dy;
    const int lim = g_cfg.Enabled ? g_cfg.MaxCells : 0;
    const bool ok = (dx <= lim && dy <= lim);

    if (g_hitLines < 200) {
        ++g_hitLines;
        Log("hit: dx=%d dy=%d lim=%d -> %s", dx, dy, lim, ok ? "当作同格" : "去走路");
    }
    return ok ? kResumeSameCell : kResumeGoMission;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v3 dll attached");
        // 线程要等 loader lock 释放才会真正跑，Sleep 之后再探针
        CreateThread(nullptr, 0, &DiagThread, nullptr, 0, nullptr);
    }
    return TRUE;
}
