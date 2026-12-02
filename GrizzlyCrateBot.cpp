// ===========================================================================
//  GrizzlyCrateBot.cpp  ——  灰熊（MTNK）自动捡箱 / 定向探测  骨架
//  ---------------------------------------------------------------------------
//  依据：YR 1.001 + Ares 3.0p1 + YRpp（Ares-Developers/YRpp, master）
//  事实来源（已核对，不是推测）：
//    · FootClass::Array   = 0x008B3DC0，类型 DynamicVectorClass<FootClass*>*
//                          —— 上一版写的 0x008B3DC4 是它的 Items 字段(+4)，差 4 字节
//    · UnitClass::Array   = 0x008B4108（同上布局）
//    · UnitClass::Type    = +0x6C4，UnitTypeClass*
//    · 箱子不是对象：MapClass 本体 0x0087F7E8，Crates 为内嵌槽位数组，
//      每槽 0x10 字节、格子坐标在 +0x0C、空槽 0xFFFFFFFF；偏移 0x158/0x15C/0x170 待校准
//    · AbstractTypeClass::get_ID() 返回 const char*（指向 ID[0x18]），
//      所以 `get_ID() == "MTNK"` 是指针比较、恒假——必须改成 UnitTypeClass::Find 比较
//    · FootClass::MoveTo(CoordStruct*) 是公有虚函数，可直接调用，不需要手工 vtable 索引
//  ---------------------------------------------------------------------------
//  【状态】语法与 API 依据已对齐 YRpp 头文件；未在 MSVC 下编译、未在游戏内跑过。
//  【编译】VS2019/2022 x86，/std:c++17，包含目录指向 YRpp 根目录；
//          输出 DLL 后改为 AresAutoCrate.dll（或你自己的名字）放进游戏根目录。
//  【安全默认】Dispatch=log：只扫描、只写日志、不动任何车。确认日志里的箱子
//          坐标正确后，再把 Dispatch=thread 打开。
// ===========================================================================

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string.h>
#include <unordered_map>

#include <YRPP.h>

// ---------------------------------------------------------------------------
// 引擎常量（全部为已验证或由已验证地址推出的值）
// ---------------------------------------------------------------------------
static constexpr uintptr_t kMapObject     = 0x0087F7E8;  // MapClass 对象本体，不是指针槽
static constexpr uintptr_t kUnitArray     = 0x008B4108;  // UnitClass::Array（可选，本版走 FootClass）
static constexpr int       kCrateSlots    = 0x100;       // Crates 槽位数
static constexpr int       kCrateStride   = 0x10;        // 每槽字节数
static constexpr int       kCrateCellOff  = 0x0C;        // 槽内格子坐标偏移
static constexpr uint32_t  kEmptyCell     = 0xFFFFFFFFu; // 空槽标记
static constexpr int       kMapMaxCells   = 1024;        // 合法坐标上界（超出视为垃圾数据）
static constexpr int       kLeptonPerCell = 256;         // 1 格 = 256 leptons

// 候选偏移：0x15C 是 v6 默认，0x158 是社区旧说法，0x170 作对照
static const int kCrateOffCandidates[] = { 0x15C, 0x158, 0x170 };

// ---------------------------------------------------------------------------
// 配置（来自 GrizzlyCrateBot.ini，段 [GrizzlyCrateBot]）
// ---------------------------------------------------------------------------
struct Config {
    bool  Enabled        = true;
    int   ScanMs         = 500;    // 扫描线程间隔（毫秒）
    int   Radius         = 10;     // 找箱半径（格，切比雪夫距离）
    int   ProbeSteps     = 5;      // 无箱时一次探测走几格
    int   ProbeFrames    = 120;    // 一次探测最多等多少帧（若单位未到达则放弃）
    int   Cooldown       = 30;     // 同一单位两次派发的间隔（帧，按扫描次数计）
    int   DispatchLog    = 0;      // 0=只记录 1=直接调用 MoveTo（跨线程，慎用）
    char  TargetType[16] = "MTNK"; // 目标车型 ID
    char  IniPath[MAX_PATH] = {};
    char  LogPath[MAX_PATH] = {};
};
static Config g_cfg;

// ---------------------------------------------------------------------------
// 每单位状态
// ---------------------------------------------------------------------------
enum Dir8 { DIR_N = 0, DIR_NE, DIR_E, DIR_SE, DIR_S, DIR_SW, DIR_W, DIR_NW };
static const int kDX[8] = {  0,  1, 1, 1, 0, -1, -1, -1 };
static const int kDY[8] = { -1, -1, 0, 1, 1,  1,  0, -1 };
static inline Dir8 ReverseDir(Dir8 d) { return static_cast<Dir8>((d + 4) & 7); }

struct UnitState {
    Dir8      SearchDir     = DIR_E;
    bool      Probing       = false;
    int       ProbeLeft     = 0;      // 剩余等待帧
    CellStruct ProbeFrom    = { -1, -1 };
    CellStruct LastCrate    = { -1, -1 };
    int       Cooldown      = 0;
    bool      PausedByFight = false;
};
static std::unordered_map<FootClass*, UnitState> g_state;

// ---------------------------------------------------------------------------
// 基础设施
// ---------------------------------------------------------------------------
static CRITICAL_SECTION g_cs;
static bool          g_csReady = false;
static uintptr_t     g_cratesOff = 0;
static bool          g_cratesOffResolved = false;
static UnitTypeClass* g_targetType = nullptr;

static inline uint32_t ReadU32(uintptr_t addr) {
    return *reinterpret_cast<const uint32_t*>(addr);
}

static void LogLine(const char* text) {
    if (!g_cfg.LogPath[0]) return;
    if (g_csReady) EnterCriticalSection(&g_cs);
    FILE* fp = fopen(g_cfg.LogPath, "a");
    if (fp) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(fp, "[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, text);
        fclose(fp);
    }
    if (g_csReady) LeaveCriticalSection(&g_cs);
}

static void BuildPaths() {
    char dll[MAX_PATH] = {};
    GetModuleFileNameA(static_cast<HMODULE>(nullptr), dll, MAX_PATH);
    char* slash = strrchr(dll, '\\');
    if (slash) *(slash + 1) = '\0';
    snprintf(g_cfg.IniPath, MAX_PATH, "%sGrizzlyCrateBot.ini", dll);
    snprintf(g_cfg.LogPath, MAX_PATH, "%sGrizzlyCrateBot.log", dll);
}

static void LoadConfig() {
    GetPrivateProfileStringA("GrizzlyCrateBot", "TargetType", "MTNK",
                             g_cfg.TargetType, sizeof(g_cfg.TargetType), g_cfg.IniPath);
    g_cfg.Enabled     = GetPrivateProfileIntA("GrizzlyCrateBot", "Enabled",       1, g_cfg.IniPath) != 0;
    g_cfg.ScanMs      = GetPrivateProfileIntA("GrizzlyCrateBot", "ScanMs",        500, g_cfg.IniPath);
    g_cfg.Radius      = GetPrivateProfileIntA("GrizzlyCrateBot", "Radius",        10,  g_cfg.IniPath);
    g_cfg.ProbeSteps  = GetPrivateProfileIntA("GrizzlyCrateBot", "ProbeSteps",    5,   g_cfg.IniPath);
    g_cfg.ProbeFrames = GetPrivateProfileIntA("GrizzlyCrateBot", "ProbeFrames",   120, g_cfg.IniPath);
    g_cfg.Cooldown    = GetPrivateProfileIntA("GrizzlyCrateBot", "Cooldown",      30,  g_cfg.IniPath);
    g_cfg.DispatchLog = GetPrivateProfileIntA("GrizzlyCrateBot", "Dispatch",      0,   g_cfg.IniPath);

    if (g_cfg.ScanMs < 200)   g_cfg.ScanMs = 200;
    if (g_cfg.Radius < 1)     g_cfg.Radius = 1;
    if (g_cfg.Radius > 60)    g_cfg.Radius = 60;
    if (g_cfg.ProbeSteps < 2) g_cfg.ProbeSteps = 2;

    // 车型解析：UnitTypeClass::Find 由 ABSTRACTTYPE_ARRAY 宏生成，遍历类型表比较 ID
    g_targetType = nullptr;
    if (g_cfg.TargetType[0] && _strcmpi(g_cfg.TargetType, "none") != 0) {
        g_targetType = UnitTypeClass::Find(g_cfg.TargetType);
    }
}

// ---------------------------------------------------------------------------
// 箱子：读 Crates 槽位
// ---------------------------------------------------------------------------
static bool ReadCrateSlot(uintptr_t off, int index, CellStruct& out) {
    const uintptr_t p = kMapObject + off + static_cast<uintptr_t>(index) * kCrateStride + kCrateCellOff;
    const uint32_t v = ReadU32(p);
    if (v == kEmptyCell) return false;
    const short x = static_cast<short>(v & 0xFFFF);
    const short y = static_cast<short>((v >> 16) & 0xFFFF);
    if (x < 0 || y < 0 || x >= kMapMaxCells || y >= kMapMaxCells) return false;
    out.X = x;
    out.Y = y;
    return true;
}

// 自校准：有效且互不重复的格子最多的偏移胜出（与 v6 的打分思路一致）
static uintptr_t ResolveCratesOffset() {
    uintptr_t best = 0x15C;
    int bestScore = -1;
    const int n = static_cast<int>(sizeof(kCrateOffCandidates) / sizeof(kCrateOffCandidates[0]));
    for (int c = 0; c < n; ++c) {
        const uintptr_t off = static_cast<uintptr_t>(kCrateOffCandidates[c]);
        int valid = 0;
        int dup = 0;
        for (int i = 0; i < kCrateSlots; ++i) {
            CellStruct cs;
            if (!ReadCrateSlot(off, i, cs)) continue;
            ++valid;
            for (int j = 0; j < i; ++j) {
                CellStruct pj;
                if (ReadCrateSlot(off, j, pj) && pj.X == cs.X && pj.Y == cs.Y) { ++dup; break; }
            }
        }
        const int score = valid * 2 - dup;
        char buf[128];
        snprintf(buf, sizeof(buf), "[autocalib] crates off=0x%X valid=%d dup=%d score=%d",
                 static_cast<unsigned>(off), valid, dup, score);
        LogLine(buf);
        if (score > bestScore) { bestScore = score; best = off; }
    }
    return best;
}

// 返回半径内最近的箱子格；没有则 false
static bool FindNearestCrate(CellStruct from, int radius, CellStruct& out) {
    if (!g_cratesOffResolved) {
        g_cratesOff = ResolveCratesOffset();
        g_cratesOffResolved = true;
    }
    int bestDist = 0x7FFFFFFF;
    bool found = false;
    for (int i = 0; i < kCrateSlots; ++i) {
        CellStruct cs;
        if (!ReadCrateSlot(g_cratesOff, i, cs)) continue;
        const int dx = cs.X - from.X;
        const int dy = cs.Y - from.Y;
        const int d = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
        if (d <= radius && d < bestDist) {
            bestDist = d;
            out = cs;
            found = true;
        }
    }
    return found;
}

// ---------------------------------------------------------------------------
// 单位筛选
//   注：Mission 值用数字，避免依赖你分支里 Mission 枚举的成员命名。
//       YR MissionClass 顺序：0 Sleep 1 Attack 2 Move 3 QMove 4 Retreat
//       5 Guard 6 Sticky 7 Enter 8 Capture 9 Eaten 10 Harvest
//       11 AreaGuard 12 Return 13 Stop 14 Ambush 15 Hunt
// ---------------------------------------------------------------------------
static bool IsIdleMission(FootClass* f) {
    // ra2diy/YRpp 分支里成员名是 CurrentMission（Ares 版叫 Mission），这里按 ra2diy 写
    const int m = static_cast<int>(f->CurrentMission);
    return m == 5 || m == 11 || m == 13 || m == 15;
}

static bool IsOurGrizzly(FootClass* f) {
    if (!f) return false;
    if (f->InLimbo || !f->IsAlive) return false;
    if (f->WhatAmI() != AbstractType::Unit) return false;
    // ra2diy/YRpp 没有 HouseClass::Player，改判"本机玩家"
    if (!f->Owner || !f->Owner->IsCurrentPlayer()) return false;

    UnitClass* u = static_cast<UnitClass*>(f);
    if (!u->Type) return false;
    if (g_targetType && u->Type != g_targetType) return false;
    return true;
}

// 单位当前格：FootClass 自带 CurrentMapCoords，无需再走 MapClass
static inline CellStruct UnitCell(FootClass* f) {
    return f->CurrentMapCoords;
}

// 地形可走判断：骨架里不接地形 API，交给引擎自己判定（MoveTo 会失败并把单位留在原地）
static bool IsCellWalkable(const CellStruct&) {
    return true;  // TODO(地形)：可换成 CellClass 的通行判定，按你的 YRpp 分支方法名填
}

static CellStruct ProbeCell(CellStruct from, Dir8 dir, int steps) {
    CellStruct cur = from;
    for (int s = 0; s < steps; ++s) {
        CellStruct next;
        next.X = static_cast<short>(cur.X + kDX[dir]);
        next.Y = static_cast<short>(cur.Y + kDY[dir]);
        if (!IsCellWalkable(next)) break;
        cur = next;
    }
    return cur;
}

static bool AtMapEdge(CellStruct c, Dir8 dir) {
    const int nx = c.X + kDX[dir];
    const int ny = c.Y + kDY[dir];
    if (nx < 0 || ny < 0 || nx >= kMapMaxCells || ny >= kMapMaxCells) return true;
    CellStruct n;
    n.X = static_cast<short>(nx);
    n.Y = static_cast<short>(ny);
    return !IsCellWalkable(n);
}

// ---------------------------------------------------------------------------
// 下发移动：FootClass::MoveTo 是公有虚函数，坐标用 lepton（1 格 = 256）
// ---------------------------------------------------------------------------
static void IssueMove(FootClass* f, CellStruct target) {
    CoordStruct crd;
    crd.X = (static_cast<int>(target.X) << 8) + kLeptonPerCell / 2;
    crd.Y = (static_cast<int>(target.Y) << 8) + kLeptonPerCell / 2;
    crd.Z = 0;
    f->MoveTo(&crd);
}

// ---------------------------------------------------------------------------
// 状态清理：单位被摧毁后指针会被复用，必须把死单位的条目摘掉
// ---------------------------------------------------------------------------
static void PruneStates() {
    for (auto it = g_state.begin(); it != g_state.end();) {
        FootClass* f = it->first;
        if (!f || !f->IsAlive || f->InLimbo) {
            it = g_state.erase(it);
        } else {
            ++it;
        }
    }
}

// ---------------------------------------------------------------------------
// 单次扫描
// ---------------------------------------------------------------------------
static void Tick() {
    // 玩家判断已在 IsOurGrizzly 里做（Owner->IsCurrentPlayer），这里不再依赖 HouseClass::Player
    DynamicVectorClass<FootClass*>& feet = *FootClass::Array;

    for (int i = 0; i < feet.Count; ++i) {
        FootClass* f = feet.GetItem(i);
        if (!IsOurGrizzly(f)) continue;

        UnitState& st = g_state[f];
        if (st.Cooldown > 0) { --st.Cooldown; continue; }

        CellStruct uc = UnitCell(f);

        // 一、战斗优先：有目标就暂停，脱离战斗后给一小段冷却，避免刚脱战就被拽走
        if (f->Target || !IsIdleMission(f)) {
            st.PausedByFight = true;
            st.Probing = false;
            continue;
        }
        if (st.PausedByFight) {
            st.PausedByFight = false;
            st.Cooldown = 5;
            continue;
        }

        // 二、有箱：下发一次移动，且同一目标格不重复下发（真正防抖靠这一条）
        CellStruct crateCell;
        if (FindNearestCrate(uc, g_cfg.Radius, crateCell)) {
            const bool same = (st.LastCrate.X == crateCell.X && st.LastCrate.Y == crateCell.Y);
            const bool enRoute = (f->Destination != nullptr);
            if (!same || !enRoute) {
                st.LastCrate = crateCell;
                st.Probing = false;
                if (g_cfg.DispatchLog) IssueMove(f, crateCell);
                char buf[160];
                snprintf(buf, sizeof(buf), "[dispatch] unit=0x%08X cell=(%d,%d) mode=%s",
                         static_cast<unsigned>(reinterpret_cast<uintptr_t>(f)),
                         crateCell.X, crateCell.Y,
                         g_cfg.DispatchLog ? "move" : "log-only");
                LogLine(buf);
                st.Cooldown = g_cfg.Cooldown;
            }
            continue;
        }

        // 三、无箱：定向探测（走一段→到点反向→再走一段，形成往返巡逻）
        CellStruct dst;
        if (!st.Probing) {
            if (AtMapEdge(uc, st.SearchDir)) {
                st.SearchDir = ReverseDir(st.SearchDir);
            }
            st.Probing = true;
            st.ProbeLeft = g_cfg.ProbeFrames;
            st.ProbeFrom = uc;
            st.LastCrate.X = -1;
            st.LastCrate.Y = -1;
            dst = ProbeCell(uc, st.SearchDir, g_cfg.ProbeSteps);
            if (g_cfg.DispatchLog) IssueMove(f, dst);
            char buf[160];
            snprintf(buf, sizeof(buf), "[probe] unit=0x%08X from=(%d,%d) to=(%d,%d) dir=%d",
                     static_cast<unsigned>(reinterpret_cast<uintptr_t>(f)),
                     uc.X, uc.Y, dst.X, dst.Y, static_cast<int>(st.SearchDir));
            LogLine(buf);
            st.Cooldown = g_cfg.Cooldown;
        } else {
            // 已在探测途中：到达目标格或超时，则解除探测并反向
            const bool arrived = (uc.X == st.ProbeFrom.X + kDX[st.SearchDir] * g_cfg.ProbeSteps) &&
                                 (uc.Y == st.ProbeFrom.Y + kDY[st.SearchDir] * g_cfg.ProbeSteps);
            if (--st.ProbeLeft <= 0 || arrived) {
                st.Probing = false;
                st.SearchDir = ReverseDir(st.SearchDir);
                st.Cooldown = g_cfg.Cooldown;
            }
        }
    }

    PruneStates();
}

// ---------------------------------------------------------------------------
// 后台线程（与 v6 相同：不依赖任何 hook 地址，能加载即能扫描）
//   注意：MoveTo 在游戏主线程之外调用存在风险。默认 Dispatch=0 只记录；
//   要真正派车，建议按 v6 的 .inj 方式挂钩子，在主线程里调用 IssueMove。
// ---------------------------------------------------------------------------
static DWORD WINAPI ScanThread(LPVOID) {
    bool inited = false;
    for (;;) {
        if (!inited) {
            BuildPaths();
            LoadConfig();
            g_cratesOff = ResolveCratesOffset();
            g_cratesOffResolved = true;
            {
                char buf[192];
                snprintf(buf, sizeof(buf), "[init] target=%s off=0x%X radius=%d probe=%d dispatch=%d",
                         g_targetType ? g_cfg.TargetType : "(all units)",
                         static_cast<unsigned>(g_cratesOff), g_cfg.Radius,
                         g_cfg.ProbeSteps, g_cfg.DispatchLog);
                LogLine(buf);
            }
            inited = true;
        }
        if (g_cfg.Enabled) Tick();
        Sleep(static_cast<DWORD>(g_cfg.ScanMs));
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 入口
// ---------------------------------------------------------------------------
extern "C" __declspec(dllexport) long __cdecl SyringeHandshake(void* info) {
    (void)info;
    return 0;   // 0 = 接受；插件被 Syringe 加载后即可运行
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        InitializeCriticalSection(&g_cs);
        g_csReady = true;
        DisableThreadLibraryCalls(hModule);
        CreateThread(nullptr, 0, ScanThread, nullptr, 0, nullptr);
    }
    return TRUE;
}

// ---------------------------------------------------------------------------
// 待核点（3 处，改这里即可，不必动上面逻辑）
//   1. 本机玩家判断：已按 ra2diy/YRpp 写成 Owner->IsCurrentPlayer()；
//      改用 Ares-Developers/YRpp 时这里换成 == HouseClass::Player
//   2. FootClass::MoveTo(CoordStruct*)：ra2diy 分支签名一致，一般无需改
//   3. CellClass 通行判断 —— 目前 IsCellWalkable 恒真，撞墙由引擎 MoveTo 自行失败
// ===========================================================================