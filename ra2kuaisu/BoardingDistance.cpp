// ===========================================================================
//  BoardingDistance.cpp  (v5)
//  ---------------------------------------------------------------------------
//  v4 实测：即使把步兵放到 5 格外右键载具，日志依然是 `hit: dx=0 dy=0`。
//  ⇒ 说明 v4 读的 EAX/EBX 并不是"两个单位的格子指针"。
//    0x51A3A9 / 0x51A3BA 处的 `call [edx+0x1B8]` 大概率返回同一个临时/静态
//    缓冲区（或返回的指针与传入缓冲无关），两次读到的必然是同一份数据，
//    所以差值恒为 0。这个读法作废。
//
//  v5 改用最可靠的一处数据：ESI（步兵自身）与 EDI（目标载具）的
//  ObjectClass::Location（+0x9C，CoordStruct，单位 lepton）。
//    这条偏移在 0x71069E 处被引擎自己用过（lea ecx,[esi+0x9C] + 复制 3 个 DWORD），
//    也曾在 v1 的 snap 日志里验证过数值会随单位移动而变。
//    1 格 = 256 leptons，所以 dx = |ΔX|/256。
//
//  日志同时打印 lepton 原始差值，方便核对"格"的换算到底对不对。
//  功能语义不变：格差 ≤ MaxCells 就跳 0x51A3DA（当作同格），否则跳 0x51A4BF（去走路）。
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
// 地址与偏移（本机 gamemd.exe 反汇编确认）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kResumeSameCell  = 0x0051A3DA; // 当作同格，继续 QueryCanEnter
static constexpr uintptr_t kResumeGoMission = 0x0051A4BF; // 原版：去走路
 
static constexpr int kLocationOffset = 0x9C;   // ObjectClass::Location（CoordStruct）
static constexpr int kLeptonPerCell  = 256;    // 1 格 = 256 leptons
 
struct RawCoord { int X, Y, Z; };
 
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
static bool   g_inited   = false;
static int    g_hitLines = 0;
 
// ---------------------------------------------------------------------------
// 写日志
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
 
    Log("init v5: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
}
 
// ---------------------------------------------------------------------------
// 主 hook：0x51A3C6 的 jne 0x51A4BF（6 字节）
//   ESI = 步兵自身，EDI = 目标（载具）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnCanEnter)
{
    EnsureInit();
 
    void* pSelf   = reinterpret_cast<void*>(R->ESI());
    void* pTarget = reinterpret_cast<void*>(R->EDI());
    if (!pSelf || !pTarget) return kResumeGoMission;
 
    const RawCoord* a = reinterpret_cast<const RawCoord*>(reinterpret_cast<const char*>(pSelf) + kLocationOffset);
    const RawCoord* b = reinterpret_cast<const RawCoord*>(reinterpret_cast<const char*>(pTarget) + kLocationOffset);
 
    int dxl = a->X - b->X; if (dxl < 0) dxl = -dxl;
    int dyl = a->Y - b->Y; if (dyl < 0) dyl = -dyl;
    const int dx = dxl / kLeptonPerCell;
    const int dy = dyl / kLeptonPerCell;
 
    const int lim = g_cfg.Enabled ? g_cfg.MaxCells : 0;
    const bool ok = (dx <= lim && dy <= lim);
 
    if (g_hitLines < 200) {
        ++g_hitLines;
        const bool sameObj = (pSelf == pTarget);
        Log("hit: dx=%d dy=%d (leptons %d/%d) lim=%d esi=%p edi=%p%s -> %s",
            dx, dy, dxl, dyl, lim, pSelf, pTarget,
            sameObj ? " [ESI==EDI 同一对象!]" : "",
            ok ? "当作同格" : "去走路");
    }
    return ok ? kResumeSameCell : kResumeGoMission;
}
 
// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v5 dll attached");
    }
    return TRUE;
}
