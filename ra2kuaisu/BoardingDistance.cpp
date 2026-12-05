// ===========================================================================
//  BoardingDistance.cpp  (v12)
//  ---------------------------------------------------------------------------
//  两份 syringe 崩溃日志的 EIP：
//      v9   : 0xC0000005 at 0x25E58A88
//      v11  : 0xC0000005 at 0x25E4722A
//  两次都落在 0x25Exxxxx，相隔不到 0x12000，且都不在 gamemd 的映像
//  （0x400000 - 0x897110）里。这个形状更像是某个被加载模块（Ares.dll）
//  内部的地址，而不是我们的插件，也不是引擎。
//
//  再回头看整条逻辑：0x4D9427 这条路径的入口只有一个 —— 0x4D92AC 的
//  `je 0x4D9425`，条件是
//      call 0x65AD30 返回 0   （找不到可进入的 link）
//      且 0x40DD70 返回 0
//  也就是说，这是“身上没有进入目标”的空闲分支。真正让步兵上车的是
//  0x4D92B2 之后的 QueryCanEnter / 0x4D93E8 那条正经流程。
//
//  我们从 v6 起做的事，是在这条空闲分支里直接调 0x00710670 把人塞进
//  乘客表 —— 相当于绕过了引擎（以及 Ares 在该处的挂钩）的上车流程。
//  v6 之所以能显示出装载成功、又出现“要塞放出来被吸回去 / 多次后卡死”，
//  正是这个绕行留下的脏状态。v9 之后叠加 Ares 内部状态不一致，崩在 Ares
//  里完全说得通。
//
//  v12 不再赌“这样装也行”，改成可开关：
//      DryRun=1（默认）  只记录，一个字节都不改，行为与原版完全一致
//      DryRun=0          恢复 v11 的装载动作
//  先用 DryRun=1 造几次建筑：不崩就说明崩因就是那个装载动作本身；
//  还崩则与本插件无关，需要从 Ares / mod 那边查。
// ===========================================================================

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <Syringe.h>

// ---------------------------------------------------------------------------
// 地址（本机 gamemd 1.001 反汇编确认，换 exe 全部失效）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kResumeAfterCall = 0x004D942C;
static constexpr uintptr_t kJumpTail        = 0x004D946C;
static constexpr uintptr_t kUpdateEnter     = 0x0070D8F0; // bool __thiscall FootClass::UpdateEnter()
static constexpr uintptr_t kPassengersAdd   = 0x00710670; // void __thiscall TechnoClass::AddPassenger(FootClass*)

// ---------------------------------------------------------------------------
// 偏移（来自 0x70D8F0 / 0x4D9427 附近实际指令）
// ---------------------------------------------------------------------------
static constexpr int  kEnterTarget   = 0x500;
static constexpr int  kValidFlags    = 0x14;
static constexpr int  kEnterFlag     = 0x90;
static constexpr int  kLocation      = 0x9C;
static constexpr int  kDestA         = 0x5A0;
static constexpr int  kDestB         = 0x5A4;
static constexpr int  kLeptonPerCell = 256;

static constexpr size_t kSelfReadable   = 0x680;
static constexpr size_t kTargetReadable = 0xB0;

// ---------------------------------------------------------------------------
struct Config {
    bool Enabled   = true;
    bool DryRun    = true;   // 默认只观察，不动引擎状态
    int  MaxCells  = 2;
    int  Verbose   = 1;
    char IniPath[MAX_PATH] = {};
};
static Config g_cfg;
static bool   g_inited = false;
static int    g_lines  = 0;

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
    g_cfg.DryRun   = GetPrivateProfileIntA(sec, "DryRun", 1, g_cfg.IniPath) != 0;
    g_cfg.MaxCells = GetPrivateProfileIntA(sec, "MaxCells", 2, g_cfg.IniPath);
    g_cfg.Verbose  = GetPrivateProfileIntA(sec, "Verbose", 1, g_cfg.IniPath);
    if (g_cfg.MaxCells < 0) g_cfg.MaxCells = 0;

    Log("init v12: Enabled=%d DryRun=%d MaxCells=%d ini=%s",
        (int)g_cfg.Enabled, (int)g_cfg.DryRun, g_cfg.MaxCells, g_cfg.IniPath);
}

// ---------------------------------------------------------------------------
// 两个保险：内存可读 / 指针指向模块映像
// ---------------------------------------------------------------------------
static bool Readable(const void* p, size_t bytes) {
    if (!p || bytes == 0) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & PAGE_NOACCESS) return false;
    if (mbi.Protect & PAGE_GUARD) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(p);
    const uintptr_t end   = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return start + bytes <= end;
}

static bool InImage(uintptr_t p) {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    return mbi.Type == MEM_IMAGE;
}

static bool LooksLikeObject(uintptr_t obj) {
    if (!Readable(reinterpret_cast<void*>(obj), 4)) return false;
    const uintptr_t vt = *reinterpret_cast<uintptr_t*>(obj);
    return InImage(vt);
}

static DWORD ResumeWith(REGISTERS* R, bool flag) {
    R->EAX((R->EAX() & 0xFFFFFF00u) | (flag ? 1u : 0u));
    return kResumeAfterCall;
}

// ---------------------------------------------------------------------------
// 主 hook：0x4D9427 的 call 0x70D8F0
// ---------------------------------------------------------------------------
EXPORT_FUNC(BoardingDistance_OnMissionEnter)
{
    EnsureInit();

    const uintptr_t self = static_cast<uintptr_t>(R->ESI());
    if (!self) return ResumeWith(R, false);

    const bool selfOk = Readable(reinterpret_cast<void*>(self), kSelfReadable)
                     && LooksLikeObject(self);

    bool doLoad = false;
    int  dxc = -1, dyc = -1;

    if (g_cfg.Enabled && g_cfg.MaxCells > 0 && selfOk) {
        void* pRaw = *reinterpret_cast<void**>(self + kEnterTarget);
        if (pRaw && LooksLikeObject(reinterpret_cast<uintptr_t>(pRaw))
                  && Readable(pRaw, kTargetReadable)) {
            const uintptr_t tgt = reinterpret_cast<uintptr_t>(pRaw);
            const unsigned char validFlag = *reinterpret_cast<unsigned char*>(tgt + kValidFlags);
            const unsigned char enterFlag = *reinterpret_cast<unsigned char*>(tgt + kEnterFlag);

            if ((validFlag & 1u) && enterFlag) {
                const int sx = *reinterpret_cast<int*>(self + kLocation);
                const int sy = *reinterpret_cast<int*>(self + kLocation + 4);
                const int tx = *reinterpret_cast<int*>(tgt + kLocation);
                const int ty = *reinterpret_cast<int*>(tgt + kLocation + 4);

                int dxl = sx - tx; if (dxl < 0) dxl = -dxl;
                int dyl = sy - ty; if (dyl < 0) dyl = -dyl;
                const int dx = dxl / kLeptonPerCell;
                const int dy = dyl / kLeptonPerCell;
                dxc = dx; dyc = dy;

                if (dx <= g_cfg.MaxCells && dy <= g_cfg.MaxCells) {
                    if (g_cfg.DryRun) {
                        if (g_lines < 300) {
                            ++g_lines;
                            Log("cand: dx=%d dy=%d (leptons %d/%d) lim=%d -> DryRun，不动引擎",
                                dx, dy, dxl, dyl, g_cfg.MaxCells);
                        }
                        // DryRun：什么都不改，交给原版
                    } else {
                        doLoad = true;
                    }
                } else if (g_lines < 300) {
                    ++g_lines;
                    Log("walk: dx=%d dy=%d (leptons %d/%d) lim=%d -> 交给原版",
                        dx, dy, dxl, dyl, g_cfg.MaxCells);
                }
            }
        }
    }

    if (!doLoad) {
        const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
            reinterpret_cast<void*>(self));
        return ResumeWith(R, vanilla);
    }

    void* pRaw = *reinterpret_cast<void**>(self + kEnterTarget);
    if (!pRaw) {
        const bool vanilla = reinterpret_cast<bool(__thiscall*)(void*)>(kUpdateEnter)(
            reinterpret_cast<void*>(self));
        return ResumeWith(R, vanilla);
    }

    *reinterpret_cast<void**>(self + kDestA) = nullptr;
    *reinterpret_cast<void**>(self + kDestB) = nullptr;
    *reinterpret_cast<void**>(self + kEnterTarget) = nullptr;
    reinterpret_cast<void(__thiscall*)(void*, void*)>(kPassengersAdd)(
        pRaw, reinterpret_cast<void*>(self));

    if (g_lines < 300) {
        ++g_lines;
        Log("act: dx=%d dy=%d lim=%d -> 装载（DryRun=0）", dxc, dyc, g_cfg.MaxCells);
    }
    return kJumpTail;
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        RawLog("load: BoardingDistance v12 dll attached");
    }
    return TRUE;
}
