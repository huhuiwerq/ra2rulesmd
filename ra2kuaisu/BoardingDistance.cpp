// ===========================================================================
//  BoardingDistance.cpp  (v6)
//  ---------------------------------------------------------------------------
//  v5 的实测把问题彻底说清了：
//      hit: dx=0 dy=0 (leptons 64/64) lim=4 esi=26A16448 edi=1864F370 -> 当作同格
//  · esi ≠ edi（不是同一对象，坐标读法正确）
//  · lepton 差只有 64（0.25 格），整场只命中 1 次
//  ⇒ 0x51A3C6 那道 jne 是"步兵已经走到载具旁边之后的最终确认"，不是
//    "要不要走过去"的决策点。远处右键时引擎先派 Enter 任务让人走过去，
//    到达后才走到那里，所以永远是 dx=0，在那放宽等于没事发生。
//
//  v6 换回真正能拦截"派发移动"的位置：FootClass::Mission_Enter 里的
//  `call 0x70D8F0`（0x4D9427，5 字节）。这段的含义是：
//      0x70D8F0 取目标的进入格 → 与自己不同格 → SetDestination + QueueMission(Move) → 返回 true
//  也就是"我要走过去"的那一刻。v6 在这里判断距离，够近就直接完成装载，
//  不再走过去：
//      ① 撤销刚下达的移动（SetDestination(nullptr, true)）
//      ② pPassenger->Transporter(+0x11C) = 载具
//      ③ 调 0x4DE630（原版 0x51A46E 处调的就是这个虚函数，内部转 EnterTransport）
//      ④ 直接跳到函数尾部算延迟（0x4D946C），本帧不再走后续
//
//  装载前自己做容量检查（Passengers / NumPassengers），避免塞爆。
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
static constexpr uintptr_t kCallUpdateEnter   = 0x004D9427; // Mission_Enter 里的 call 0x70D8F0
static constexpr uintptr_t kResumeAfterCall   = 0x004D942C; // call 下一条：test al,al
static constexpr uintptr_t kJumpTail          = 0x004D946C; // Mission_Enter 尾部（算延迟帧）
static constexpr uintptr_t kUpdateEnterFn     = 0x0070D8F0; // 派发移动到进入格
static constexpr uintptr_t kEnterTransportWrap = 0x004DE630; // 虚函数体：Transporter 赋值+EnterTransport

static constexpr int kEnterTargetOffset = 0x500; // FootClass 内"要进去的目标"
static constexpr int kTransporterOffset = 0x11C; // TechnoClass 内 Transporter
static constexpr int kLocationOffset    = 0x9C;  // ObjectClass::Location
static constexpr int kLeptonPerCell     = 256;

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
static bool   g_inited = false;
static int    g_lines  = 0;

// ---------------------------------------------------------------------------
// 日志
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

    Log("init v6: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
}

// 回到 0x4D942C 前必须写 AL（那里是 test al,al）
static DWORD ResumeWith(REGISTERS* R, bool al) {
    R->EAX((R->EAX() & 0xFFFFFF00u) | (al ? 1u : 0u));
    return kResumeAfterCall;
}

// ---------------------------------------------------------------------------
// 主 hook：Mission_Enter 里的 call 0x70D8F0
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    FootClass* pSelf = reinterpret_cast<FootClass*>(R->ESI());
    if (!pSelf || pSelf->InLimbo) return ResumeWith(R, false);

    // 原 call 已被 hook 覆盖，必须自己调，否则"派发移动"这一步会断链
    const bool vanilla = reinterpret_cast<bool(__thiscall*)(FootClass*)>(kUpdateEnterFn)(pSelf);
    if (!vanilla) return ResumeWith(R, false);   // false = 已同格/目标无效，交回原逻辑

    if (!g_cfg.Enabled || g_cfg.MaxCells <= 0) return ResumeWith(R, true);

    void* pRaw = *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kEnterTargetOffset);
    if (!pRaw) return ResumeWith(R, true);

    AbstractClass* pTarget = reinterpret_cast<AbstractClass*>(pRaw);
    const AbstractType wt = pTarget->WhatAmI();
    if (wt != AbstractType::Unit && wt != AbstractType::Building) return ResumeWith(R, true);

    const RawCoord* a = reinterpret_cast<const RawCoord*>(reinterpret_cast<const char*>(pSelf) + kLocationOffset);
    const RawCoord* b = reinterpret_cast<const RawCoord*>(reinterpret_cast<const char*>(pTarget) + kLocationOffset);
    int dxl = a->X - b->X; if (dxl < 0) dxl = -dxl;
    int dyl = a->Y - b->Y; if (dyl < 0) dyl = -dyl;
    const int dx = dxl / kLeptonPerCell;
    const int dy = dyl / kLeptonPerCell;

    if (dx > g_cfg.MaxCells || dy > g_cfg.MaxCells) {
        if (g_lines < 200) { ++g_lines; Log("walk: dx=%d dy=%d lim=%d -> 继续走过去", dx, dy, g_cfg.MaxCells); }
        return ResumeWith(R, true);
    }

    // 容量检查，避免把载具塞爆
    TechnoClass* pTrans = reinterpret_cast<TechnoClass*>(pTarget);
    TechnoTypeClass* pType = pTrans->GetTechnoType();
    if (!pType || pType->Passengers <= 0 || pTrans->Passengers.NumPassengers >= pType->Passengers) {
        if (g_lines < 200) { ++g_lines; Log("deny: 载具满员或不可载人 (cap=%d, cur=%d)", pType ? pType->Passengers : -1, pTrans->Passengers.NumPassengers); }
        return ResumeWith(R, true);
    }

    // ① 撤销刚下达的移动
    pSelf->SetDestination(nullptr, true);
    // ② 登记 Transporter
    *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kTransporterOffset) = pTarget;
    // ③ 执行装载（内部转 EnterTransport）
    reinterpret_cast<void(__thiscall*)(TechnoClass*, FootClass*)>(kEnterTransportWrap)(pTrans, pSelf);

    if (g_lines < 200) {
        ++g_lines;
        Log("enter: dx=%d dy=%d (leptons %d/%d) lim=%d -> 直接装载 (%d/%d)",
            dx, dy, dxl, dyl, g_cfg.MaxCells, pTrans->Passengers.NumPassengers, pType->Passengers);
    }
    return kJumpTail;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v6 dll attached");
    }
    return TRUE;
}
