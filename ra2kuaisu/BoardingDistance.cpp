// ===========================================================================
//  BoardingDistance.cpp  (v4, 判定版)
//  ---------------------------------------------------------------------------
//  v3 实测结果：日志里只有
//      load: BoardingDistance v3 dll attached   （出现了两次）
//  没有 `probe:`，也没有 `hit:`。
//
//  ⇒ DLL 确实被 LoadLibrary 了（情况 A 排除）。
//  ⇒ 但 DllMain 里 CreateThread 起的诊断线程没有真正跑到（loader lock 下不可靠），
//    所以拿不到 hook 字节状态。
//
//  v4 换一个不依赖线程的办法：再加一条"心跳" hook。
//    0x4D9296 = FootClass::Mission_Enter 里的 `call 0x65AD30`（5 字节），
//    只要单位在执行 Enter 任务，这一帧必然经过。
//    心跳 hook 里我们自己代劳这次 call（同一个函数、同样的 thiscall + 1 个栈参数），
//    然后把返回值写回 EAX，再跳回 0x4D929B，栈与原版一致。
//
//  于是三种情况可以彻底分开：
//    · 有 load:，有 hb:，有 hit:   → 一切正常
//    · 有 load:，无 hb:            → .inj 的 hook 条目根本没被采纳（情况 B）
//    · 有 load:，有 hb:，无 hit:   → hook 机制正常，但 0x51A3C6 没被调用（情况 C）
//
//  功能逻辑与 v2/v3 相同：把 0x51A3C6 的 jne 放宽成"格数差 ≤ MaxCells"。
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
static constexpr uintptr_t kMainHookAddr    = 0x0051A3C6; // jne rel32（6 字节）
static constexpr uintptr_t kResumeSameCell  = 0x0051A3DA; // 当作同格，继续 QueryCanEnter
static constexpr uintptr_t kResumeGoMission = 0x0051A4BF; // 原版：去走路
 
static constexpr uintptr_t kPingHookAddr    = 0x004D9296; // call 0x65AD30（5 字节）
static constexpr uintptr_t kPingCallee      = 0x0065AD30;
static constexpr uintptr_t kPingResume      = 0x004D929B; // call 的下一条 test eax,eax
 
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
static bool   g_inited  = false;
static int    g_hitLines = 0;
static int    g_hbLines  = 0;
 
// ---------------------------------------------------------------------------
// 裸写日志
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
 
    Log("init v4: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
}
 
// ---------------------------------------------------------------------------
// 心跳 hook：0x4D9296 的 call 0x65AD30
//   原指令：push 0 ; call 0x65AD30 ; test eax,eax
//   我们自己代劳这次调用（thiscall，ecx = esi = 单位，栈上 1 个参数 0）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnterPing)
{
    EnsureInit();
 
    FootClass* pThis = reinterpret_cast<FootClass*>(R->ESI());
    if (g_hbLines < 5) {
        ++g_hbLines;
        Log("hb: Mission_Enter reached, this=%p", pThis);
    }
 
    const bool ret = reinterpret_cast<bool(__thiscall*)(FootClass*, int)>(kPingCallee)(pThis, 0);
    R->EAX(ret ? 1u : 0u);
    return kPingResume;
}
 
// ---------------------------------------------------------------------------
// 主 hook：0x51A3C6 的 jne 0x51A4BF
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
        RawLog("load: BoardingDistance v4 dll attached");
    }
    return TRUE;
}
