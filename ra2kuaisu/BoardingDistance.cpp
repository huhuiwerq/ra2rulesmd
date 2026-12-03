// ===========================================================================
//  BoardingDistance.cpp  ——  让步兵/载具"隔几格也能上车"的 Syringe 插件
//  ---------------------------------------------------------------------------
//  目标环境：红警2 尤里的复仇 1.001（gamemd.exe 4,813,072 B）+ Ares 3.0p1 + Syringe
//  依据全部来自对本机 gamemd.exe 的反汇编（不是推测）：
//
//    · FootClass::Mission_Enter            = 0x004D9290
//        —— 进入任务的每帧逻辑；函数体 0x4D9294 起 push ecx/push esi/mov esi,ecx
//    · 0x004D9427 = call 0x70D8F0          ← 本插件唯一 hook 点（5 字节，正好一条 call）
//    · FootClass::UpdateEnter              = 0x0070D8F0
//        —— 由 Mission_Enter 调用：取"进入目标"的格子，若与自己所在格不同就
//           SetDestination + QueueMission(Move, 2)，返回 true；否则返回 false
//    · 0x0070D91F / 0x0070D931 = cmp ax/cx,[0xB0EA50]  ← 原版只有"格子是否相同"
//           这一种判断，没有浮点距离、没有阈值常量
//    · TechnoClass::EnterTransport         = 0x00710670
//        —— 真正把乘客塞进载具；全 .text 只有一个 call 点 0x4DE639，
//           而 0x4DE630 本身是虚函数（vtable 索引 229）
//
//  ⇒ 原版"上车距离"并不存在可调参数：引擎要求走到载具所在格才进车。
//     所谓"改距离"，只能是插件自己补一个距离判定，然后替引擎完成剩下的动作。
//
//  ---------------------------------------------------------------------------
//  【工作方式】
//    hook 0x4D9427 后，我们必须自己调用 0x70D8F0（因为原 call 指令已被覆盖），
//    拿到原版结果 vanilla，再判断：
//      距离 ≤ MaxLeptons 且目标是载具/建筑时
//         Mode=1：把乘客坐标移到目标坐标（引擎下一帧自然判定"同格"→ 上车）
//         Mode=2：直接调用 0x710670 完成装载（更快，但绕过引擎的部分检查）
//      否则原样返回，一行都不改。
//
//  【状态】语法按 ra2diy/YRpp 与 Syringe.h 对齐；未在 MSVC 下编译、未在游戏内实测。
//  【安全默认】Mode=1（靠引擎自己收尾，副作用最小）；确认有效后再试 Mode=2。
// ===========================================================================

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include <YRPP.h>
#include <Syringe.h>

// ---------------------------------------------------------------------------
// 引擎地址（均由本机 gamemd.exe 反汇编确认）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kHookCallUpdateEnter = 0x004D9427; // Mission_Enter 内的 call
static constexpr uintptr_t kResumeAfterCall     = 0x004D942C; // call 的下一条：test al,al
static constexpr uintptr_t kJumpTail            = 0x004D946C; // Mission_Enter 尾部（算延迟帧）
static constexpr uintptr_t kUpdateEnterFn       = 0x0070D8F0;
static constexpr uintptr_t kEnterTransportFn    = 0x00710670;

// 成员偏移（反汇编实证）
static constexpr int kEnterTargetOffset = 0x500; // FootClass 内"要进去的目标"
static constexpr int kLocationOffset    = 0x9C;  // ObjectClass::Location（CoordStruct）
static constexpr int kLeptonPerCell     = 256;   // 1 格 = 256 leptons

struct RawCoord { int X, Y, Z; };

static inline RawCoord* CoordOf(void* p) {
    return reinterpret_cast<RawCoord*>(reinterpret_cast<char*>(p) + kLocationOffset);
}

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------
struct Config {
    bool  Enabled    = true;
    int   MaxLeptons = 512;   // 允许上车的最大横/纵距离；256 = 1 格
    int   Mode       = 1;     // 1 = 移动坐标（稳） 2 = 直接装载（快）
    int   Verbose    = 1;     // 1 = 写日志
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
    g_cfg.Enabled    = GetPrivateProfileIntA(sec, "Enabled", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxLeptons = GetPrivateProfileIntA(sec, "MaxLeptons", 512, g_cfg.IniPath);
    g_cfg.Mode       = GetPrivateProfileIntA(sec, "Mode", 1, g_cfg.IniPath);
    g_cfg.Verbose    = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);

    if (g_cfg.MaxLeptons < 0) g_cfg.MaxLeptons = 0;
    if (g_cfg.Mode != 2)      g_cfg.Mode = 1;
    Log("init: Enabled=%d MaxLeptons=%d (%d.%02d 格) Mode=%d ini=%s",
        (int)g_cfg.Enabled, g_cfg.MaxLeptons,
        g_cfg.MaxLeptons / kLeptonPerCell, (g_cfg.MaxLeptons % kLeptonPerCell) * 100 / kLeptonPerCell,
        g_cfg.Mode, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 距离判断（方形范围，和原版"格子相同"的语义最接近，不带 sqrt）
// ---------------------------------------------------------------------------
static bool InsideRange(void* a, void* b, int maxLeptons) {
    RawCoord* pa = CoordOf(a);
    RawCoord* pb = CoordOf(b);
    if (!pa || !pb) return false;
    int dx = pa->X - pb->X; if (dx < 0) dx = -dx;
    int dy = pa->Y - pb->Y; if (dy < 0) dy = -dy;
    int dz = pa->Z - pb->Z; if (dz < 0) dz = -dz;
    return dx <= maxLeptons && dy <= maxLeptons && dz <= kLeptonPerCell;
}

static bool IsBoardableKind(AbstractClass* pTarget) {
    const AbstractType wt = pTarget->WhatAmI();
    return wt == AbstractType::Unit || wt == AbstractType::Building || wt == AbstractType::Aircraft;
}

// Mode=1：把乘客搬到目标坐标，剩下的交给引擎
static void SnapToTarget(FootClass* pPassenger, AbstractClass* pTarget) {
    CoordStruct dst = *reinterpret_cast<CoordStruct*>(reinterpret_cast<char*>(pTarget) + kLocationOffset);
    pPassenger->SetLocation(dst);
    Log("snap: passenger=%p -> (%d,%d,%d)", pPassenger, dst.X, dst.Y, dst.Z);
}

// Mode=2：直接调 EnterTransport，成功返回 true
static bool ForceEnter(FootClass* pPassenger, AbstractClass* pTarget) {
    TechnoClass* pTrans = reinterpret_cast<TechnoClass*>(pTarget);
    TechnoTypeClass* pType = pTrans->GetTechnoType();
    if (!pType) return false;
    const int cap = pType->Passengers;
    if (cap <= 0) return false;
    if (pTrans->Passengers.NumPassengers >= cap) return false;

    reinterpret_cast<void(__thiscall*)(TechnoClass*, FootClass*)>(kEnterTransportFn)(pTrans, pPassenger);
    Log("force: passenger=%p -> transport=%p (%d/%d)",
        pPassenger, pTrans, pTrans->Passengers.NumPassengers, cap);
    return true;
}

// ---------------------------------------------------------------------------
// 唯一 hook：FootClass::Mission_Enter 里的 call 0x70D8F0
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    FootClass* pThis = reinterpret_cast<FootClass*>(R->ESI());
    if (!pThis || pThis->InLimbo) return kResumeAfterCall;

    // 原 call 已被 hook 覆盖，必须自己调一次，否则引擎的移动派发会断链
    bool vanilla = reinterpret_cast<bool(__thiscall*)(FootClass*)>(kUpdateEnterFn)(pThis);

    if (!vanilla || !g_cfg.Enabled || g_cfg.MaxLeptons <= 0) return kResumeAfterCall;

    AbstractClass* pTarget = *reinterpret_cast<AbstractClass**>(reinterpret_cast<char*>(pThis) + kEnterTargetOffset);
    if (!pTarget || !IsBoardableKind(pTarget)) return kResumeAfterCall;
    if (!InsideRange(pThis, pTarget, g_cfg.MaxLeptons)) return kResumeAfterCall;

    if (g_cfg.Mode == 1) {
        SnapToTarget(pThis, pTarget);
        return kResumeAfterCall;   // AL 保持 vanilla=true，引擎下帧按"已到"处理
    }

    if (ForceEnter(pThis, pTarget)) return kJumpTail;  // 已装载，跳过本帧收尾
    return kResumeAfterCall;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) {
    return TRUE;   // 什么都不做：初始化推迟到第一次 hook 调用，避免 DllMain 里碰文件系统
}