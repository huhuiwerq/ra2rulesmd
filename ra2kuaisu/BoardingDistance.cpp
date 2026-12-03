// ===========================================================================
//  BoardingDistance.cpp  (v2)  ——  隔几格也能上车
//  ---------------------------------------------------------------------------
//  v1 的 hook 选错了地方，实测无效：日志里 snap 反复触发，人始终没进车。
//  原因：原版"上车"不是在 FootClass::Mission_Enter 里判定的，而是在
//        InfantryClass::ReceiveCommand 的右键分支里一次性判定并执行。
//
//  v2 直接改这个判定本身（地址全部来自本机 gamemd.exe 反汇编）：
//
//    0x51A3A0  mov edx,[edi]            ; edi = 目标载具
//    0x51A3A9  call [edx+0x1B8]         ; 载具 -> GetMapCoords(&cell)
//    0x51A3BA  call [edx+0x1B8]         ; 步兵 -> GetMapCoords(&cell)
//    0x51A3C0  mov cx,[eax]             ; 步兵格 X
//    0x51A3C3  cmp cx,[ebx]             ; 与载具格 X 比较
//    0x51A3C6  jne 0x51A4BF             ; ← v2 就 hook 这里（6 字节）
//    0x51A3CC  mov dx,[eax+2]           ; 步兵格 Y
//    0x51A3D0  cmp dx,[ebx+2]           ; 与载具格 Y 比较
//    0x51A3D4  jne 0x51A4BF
//    0x51A3DA  cmp edi,[esi+0x5A4]      ; 目标 == Destination
//    0x51A3E6  push 0xF ; call [..+0x278]; QueryCanEnter
//    0x51A3F3  cmp eax,1 ; jne 0x51A488  ; 被拒 -> 设 Enter 任务
//    0x51A463  mov [esi+0x11C],edi      ; 乘客.Transporter = 载具
//    0x51A46E  call [edx+0x394]         ; 载具.EnterTransport(乘客)
//
//  也就是说：原版要求"步兵与载具在同一格"才继续，否则转身去走路。
//  v2 把这个"同格"放宽成"格数差 ≤ MaxCells"，其余流程（Destination 检查、
//  QueryCanEnter、Transporter 赋值、EnterTransport）全部交回引擎，不碰。
//
//  MaxCells=0 时行为与原版完全一致（退化为"必须同格"）。
//
//  【状态】地址经反汇编确认；编译与实机效果待验证。
// ===========================================================================

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <YRPP.h>
#include <Syringe.h>

// ---------------------------------------------------------------------------
// 地址（均由本机 gamemd.exe 反汇编确认）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kResumeSameCell  = 0x0051A3DA; // 当作"同格"，继续 QueryCanEnter
static constexpr uintptr_t kResumeGoMission = 0x0051A4BF; // 原版：不满足，设 Enter 任务走过去

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------
struct Config {
    bool  Enabled  = true;
    int   MaxCells = 2;       // 允许上车的最大横/纵格数差；0 = 原版行为
    int   Verbose  = 1;
    char  IniPath[MAX_PATH] = {};
    char  LogPath[MAX_PATH] = {};
};
static Config g_cfg;
static bool   g_inited = false;

static void BuildPaths() {
    char dll[MAX_PATH] = {};
    GetModuleFileNameA(static_cast<HMODULE>(nullptr), dll, MAX_PATH);
    char* slash = strrchr(dll, '\\');
    if (slash) *(slash + 1) = '\0';
    snprintf(g_cfg.IniPath, MAX_PATH, "%sBoardingDistance.ini", dll);
    snprintf(g_cfg.LogPath, MAX_PATH, "%sBoardingDistance.log", dll);
}

static void Log(const char* fmt, ...) {
    if (!g_cfg.Verbose || !g_cfg.LogPath[0]) return;
    FILE* fp = fopen(g_cfg.LogPath, "a");
    if (!fp) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(fp, "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap; va_start(ap, fmt); vfprintf(fp, fmt, ap); va_end(ap);
    fputc('\n', fp);
    fclose(fp);
}

static void EnsureInit() {
    if (g_inited) return;
    g_inited = true;
    BuildPaths();
    const char* sec = "BoardingDistance";
    g_cfg.Enabled  = GetPrivateProfileIntA(sec, "Enabled", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxCells = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose  = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;
    Log("init v2: Enabled=%d MaxCells=%d ini=%s",
        (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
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
    if (dx <= lim && dy <= lim) {
        if (dx || dy) Log("enter: dx=%d dy=%d lim=%d -> 当作同格", dx, dy, lim);
        return kResumeSameCell;
    }
    return kResumeGoMission;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) {
    return TRUE;   // 初始化推迟到第一次 hook 调用
}