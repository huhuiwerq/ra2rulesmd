// ===========================================================================
//  BoardingDistance.cpp  (v9)
//  ---------------------------------------------------------------------------
//  先说明日志里那个 "v7" 是怎么回事：v8 我只改了返回值写回方式，忘了改
//  DllMain 里的版本字符串，所以你看到的 "v7 dll attached" 其实跑的很可能
//  就是 v8。已在本版修正为 v9，以后以这行判断版本。
//
//  为什么 v8 仍然卡死：
//    v8 把 hook 放在 0x4D9296（Mission_Enter 每帧必经的 call 0x65AD30），
//    为了覆盖"有 link / 多选"的路径。但那一处是**每帧**执行，而我们的逻辑
//    要读 EnterTarget(+0x500) 并调用 pTarget->WhatAmI()（虚函数）。
//    一旦目标在途中被摧毁、被装走，EnterTarget 就成了悬空指针，
//    每帧去解引用它必然崩——日志里那一百多条同坐标 walk 之后突然死掉，
//    正是这个形状。v6 挂的 0x4D9427 只在"要开始走路"那一刻触发，
//    频次低得多，所以没撞上。
//
//  v9 的取舍：先保稳定，回到 v6 那个已经实测跑通的挂点
//    · hook 0x4D9427（Mission_Enter 里的 call 0x70D8F0）
//    · 装载后清 EnterTarget / Destination（防止战斗要塞放出后被吸回去）
//    · 装载前查 Transporter / 目标 InLimbo / 容量
//  代价：这个挂点只在"无 link"分支上，多选时已建立 link 的单位可能仍会
//  走到附近才上车。先把"不崩"稳住，多选再单独处理。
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
static constexpr uintptr_t kResumeAfterCall   = 0x004D942C; // call 0x70D8F0 的下一条
static constexpr uintptr_t kJumpTail          = 0x004D946C; // Mission_Enter 尾部
static constexpr uintptr_t kUpdateEnterFn     = 0x0070D8F0;
static constexpr uintptr_t kEnterTransportWrap = 0x004DE630;

static constexpr int kEnterTargetOffset = 0x500;
static constexpr int kDestinationOffset = 0x5A4;
static constexpr int kTransporterOffset = 0x11C;
static constexpr int kLocationOffset    = 0x9C;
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

    Log("init v9: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
}

static DWORD ResumeWith(REGISTERS* R, bool al) {
    R->EAX((R->EAX() & 0xFFFFFF00u) | (al ? 1u : 0u));
    return kResumeAfterCall;
}

// ---------------------------------------------------------------------------
// 主 hook：0x4D9427 的 call 0x70D8F0
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    FootClass* pSelf = reinterpret_cast<FootClass*>(R->ESI());
    if (!pSelf || pSelf->InLimbo) return ResumeWith(R, false);

    const bool vanilla = reinterpret_cast<bool(__thiscall*)(FootClass*)>(kUpdateEnterFn)(pSelf);
    if (!vanilla) return ResumeWith(R, false);
    if (!g_cfg.Enabled || g_cfg.MaxCells <= 0) return ResumeWith(R, true);

    if (*reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kTransporterOffset))
        return ResumeWith(R, true);

    void* pRaw = *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kEnterTargetOffset);
    if (!pRaw) return ResumeWith(R, true);

    ObjectClass* pTarget = reinterpret_cast<ObjectClass*>(pRaw);
    if (pTarget->InLimbo) return ResumeWith(R, true);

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

    TechnoClass* pTrans = reinterpret_cast<TechnoClass*>(pTarget);
    TechnoTypeClass* pType = pTrans->GetTechnoType();
    if (!pType || pType->Passengers <= 0 || pTrans->Passengers.NumPassengers >= pType->Passengers) {
        if (g_lines < 200) { ++g_lines; Log("deny: 满员或不可载人 (cap=%d, cur=%d)", pType ? pType->Passengers : -1, pTrans->Passengers.NumPassengers); }
        return ResumeWith(R, true);
    }

    pSelf->SetDestination(nullptr, true);
    *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kTransporterOffset) = pTarget;
    reinterpret_cast<void(__thiscall*)(TechnoClass*, FootClass*)>(kEnterTransportWrap)(pTrans, pSelf);
    // 防止下一帧再装一次（战斗要塞放出后被吸回去就是这里没清）
    *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kEnterTargetOffset) = nullptr;
    *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kDestinationOffset) = nullptr;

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
        RawLog("load: BoardingDistance v9 dll attached");
    }
    return TRUE;
}
