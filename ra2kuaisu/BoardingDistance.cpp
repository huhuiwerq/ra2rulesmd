// ===========================================================================
//  BoardingDistance.cpp  (v8)
//  ---------------------------------------------------------------------------
//  v6 实测：单个单位 4 格内直接进车正常（enter 计数递增），但暴露三个问题：
//
//   1. 多选后仍要走到附近才进车
//      原因：v6 挂的 0x4D9427 在 Mission_Enter 的"无 link"分支上；
//      多选/已建立 link 时引擎走 0x4D92ED 那条分支，根本不会到 0x4D9427。
//
//   2. 从战斗要塞放出后，坦克又被装回去、再出来，反复
//      原因：放出后乘客的 EnterTarget(+0x500) 仍指着要塞，Mission 还是 Enter，
//      于是 v6 的 hook 立刻又把它装回去。
//
//   3. 多次之后游戏卡死
//      同上，反复进入/放出会让载具的乘客链和 InLimbo 状态错乱，最终卡死。
//
//  v7 的改法：
//   · hook 前移到函数更早的位置 0x4D9296（`call 0x65AD30`，5 字节）。
//     这一句在两条分支之前，多选、有 link、无 link 全都会经过，覆盖问题 1。
//   · 装载成功后**主动清空 EnterTarget(+0x500) 与 Destination(+0x5A4)**，
//     让下一帧 0x70D8F0 直接返回"无目标"，不会再装第二次 → 解决问题 2。
//   · 装载前增加两道闸：Transporter(+0x11C) 已非空（已在车里）、目标 InLimbo，
//     任何一条成立就直接放行 → 减少问题 3 的状态错乱。
//
//  原版 call 由我们代劳（同样的 thiscall + 一个栈参数 0），返回值写回 EAX，
//  再跳回 0x4D929B，栈与原版一致。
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
static constexpr uintptr_t kCallee         = 0x0065AD30; // 0x4D9296 原本 call 的
static constexpr uintptr_t kResume         = 0x004D929B; // call 的下一条 test eax,eax
static constexpr uintptr_t kJumpTail       = 0x004D946C; // Mission_Enter 尾部（算延迟帧）
static constexpr uintptr_t kEnterTransportWrap = 0x004DE630; // Transporter 赋值 + EnterTransport

static constexpr int kEnterTargetOffset = 0x500; // FootClass::EnterTarget
static constexpr int kDestinationOffset = 0x5A4; // FootClass::Destination
static constexpr int kTransporterOffset = 0x11C; // TechnoClass::Transporter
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

    Log("init v7: Enabled=%d MaxCells=%d ini=%s", (int)g_cfg.Enabled, g_cfg.MaxCells, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 主 hook：Mission_Enter 里的 call 0x65AD30（0x4D9296，5 字节）
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    FootClass* pSelf = reinterpret_cast<FootClass*>(R->ESI());

    // 代劳原版调用。注意：0x65AD30 返回的是**对象指针**（link），不是 bool。
    // 0x4D92B4 的 push eax 会把这个 EAX 直接当作 QueryCanEnter 的目标参数，
    // v7 把它截断成 0/1 后，引擎拿“指针 1”去解引用，于是开局就卡死。
    void* ret = reinterpret_cast<void*(__thiscall*)(FootClass*, int)>(kCallee)(pSelf, 0);
    R->EAX(static_cast<DWORD>(reinterpret_cast<uintptr_t>(ret)));

    if (!pSelf) return kResume;
    if (pSelf->InLimbo) return kResume;                                  // 已经不在场上了
    if (*reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kTransporterOffset))
        return kResume;                                                   // 已在某个载具里
    if (!g_cfg.Enabled || g_cfg.MaxCells <= 0) return kResume;

    void* pRaw = *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kEnterTargetOffset);
    if (!pRaw) return kResume;

    ObjectClass* pTarget = reinterpret_cast<ObjectClass*>(pRaw);
    if (pTarget->InLimbo) return kResume;                                 // 目标已进 limbo（例如刚被装走）

    const AbstractType wt = pTarget->WhatAmI();
    if (wt != AbstractType::Unit && wt != AbstractType::Building) return kResume;

    const RawCoord* a = reinterpret_cast<const RawCoord*>(reinterpret_cast<const char*>(pSelf) + kLocationOffset);
    const RawCoord* b = reinterpret_cast<const RawCoord*>(reinterpret_cast<const char*>(pTarget) + kLocationOffset);
    int dxl = a->X - b->X; if (dxl < 0) dxl = -dxl;
    int dyl = a->Y - b->Y; if (dyl < 0) dyl = -dyl;
    const int dx = dxl / kLeptonPerCell;
    const int dy = dyl / kLeptonPerCell;

    if (dx > g_cfg.MaxCells || dy > g_cfg.MaxCells) {
        if (g_lines < 200) { ++g_lines; Log("walk: dx=%d dy=%d lim=%d -> 继续走过去", dx, dy, g_cfg.MaxCells); }
        return kResume;
    }

    TechnoClass* pTrans = reinterpret_cast<TechnoClass*>(pTarget);
    TechnoTypeClass* pType = pTrans->GetTechnoType();
    if (!pType || pType->Passengers <= 0 || pTrans->Passengers.NumPassengers >= pType->Passengers) {
        if (g_lines < 200) { ++g_lines; Log("deny: 满员或不可载人 (cap=%d, cur=%d)", pType ? pType->Passengers : -1, pTrans->Passengers.NumPassengers); }
        return kResume;
    }

    // ① 撤销刚下达的移动
    pSelf->SetDestination(nullptr, true);
    // ② 登记 Transporter
    *reinterpret_cast<void**>(reinterpret_cast<char*>(pSelf) + kTransporterOffset) = pTarget;
    // ③ 装载（内部转 EnterTransport）
    reinterpret_cast<void(__thiscall*)(TechnoClass*, FootClass*)>(kEnterTransportWrap)(pTrans, pSelf);
    // ④ 关键：清掉"进入目标"和 Destination，防止下一帧又装一次
    //    （战斗要塞放出乘客后，EnterTarget 仍指着要塞，不清就会立刻被装回去）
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
        RawLog("load: BoardingDistance v7 dll attached");
    }
    return TRUE;
}
