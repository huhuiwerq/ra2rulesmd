// ============================================================
//  AutoCrateHook.cpp — 红警2 自动捡宝箱 · Syringe 注入版3.9
//
//  这是一个 32 位 DLL，由 Syringe 注入到 gamemd.exe 进程内运行。
//  和 exe 版的区别：不需要 OpenProcess，直接读写游戏地址空间；
//  代价是崩了就崩整个游戏。
//
//  约定要点（按 Syringe/SyringeEx 的公开 ABI）：
//   1. 必须是 32 位 DLL（gamemd.exe 是 32 位进程）。
//   2. 靠 .syhks00 段被识别为 hook host。本骨架只放一条全 0 的
//      空声明：加载器会跳过它，但不会拒绝这个 DLL。
//   3. DllMain 里只做 CreateThread，绝不在加载器锁里干活。
//   4. 可选导出 SyringeHandshake；本骨架默认不导出（不实现也能加载）。
//   5. 退出靠热键：F9 暂停/继续，F10 卸载线程。
//
//  注入后行为（全部参数读 DLL 同目录的 AutoCrate_config.ini）：
//    读箱子链 → 按坦克周围 radius 格筛选 → 按顺序捡 → 半径内没箱子就巡逻
//
//  编译：见 AutoCrateHook_build.bat（x86）
//  仅限单机。联机使用属于作弊。
// ============================================================
 
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
 
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <vector>
 
#include "AutoCrate_SyringeCompat.h"
 
// 让空声明段在最终映像里保留（防止链接器 /OPT:REF 扔掉）
SYRINGE_EMPTY_HOOK_DECL(g_empty_hook_decl);
 
// ============================================================
// 全局状态
// ============================================================
 
static HINSTANCE g_hinst = nullptr;
static HANDLE g_thread = nullptr;
static volatile LONG g_stop = 0;
static volatile LONG g_paused = 0;
static std::string g_dir;      // DLL 所在目录
static std::FILE* g_logFile = nullptr;
 
static const int kCellW = 128;
static const int kLepton = 256;
 
using Pos = std::pair<int, int>;
 
inline int XyCell(int x, int y) { return y * kCellW + x; }
inline Pos CellXy(int cell) { return Pos(cell % kCellW, cell / kCellW); }
inline int LeptonToCell(std::uint32_t v) { return (int)(v / kLepton); }
inline bool ValidXy(Pos p) {
    return p.first >= 0 && p.first < kCellW && p.second >= 0 && p.second < kCellW;
}
 
// ============================================================
// 日志（DLL 没有控制台：OutputDebugString + 文件）
// ============================================================
 
static void Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
 
    OutputDebugStringA("[AutoCrateHook] ");
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
 
    if (g_logFile) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        std::fprintf(g_logFile, "[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, buf);
        std::fflush(g_logFile);
    }
}
 
// ============================================================
// 进程内内存访问（SEH 包住，读不到就返回 false，绝不炸游戏）
// ============================================================
 
static bool SafeRead32(std::uint32_t addr, std::uint32_t* out) {
    __try {
        *out = *(volatile std::uint32_t*)(std::uintptr_t)addr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
 
static bool SafeWrite32(std::uint32_t addr, std::uint32_t value) {
    __try {
        *(volatile std::uint32_t*)(std::uintptr_t)addr = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
 
// ============================================================
// 配置（只读 DLL 同目录 AutoCrate_config.ini，字段与 exe 版一致）
// ============================================================
 
enum Metric { kCheb = 0, kManhattan = 1, kEuclid = 2 };
enum CellMode { kPacked = 0, kBytes = 1, kPair = 2 };
 
struct Cfg {
    std::uint32_t base = 0x0087F940;
    int nextOff = 0;
    int cellOff = 0x10;
    CellMode cellMode = kPacked;
    int nodeSize = 0x100;
    int maxNodes = 512;
 
    std::uint32_t tankAddr = 0;
    int offX = 0, offY = 0;
 
    int radius = 8;
    Metric metric = kCheb;
 
    int order = 0;  // 0 = 近到远, 1 = 链表顺序
    double timeoutSec = 20.0;
    double reissueSec = 4.0;
    double blackTtlSec = 45.0;
 
    bool patrolEnable = true;
    int patrolSteps = 6;
    std::string patrolDir = "random";
    double patrolSpeed = 3.0;
    bool patrolAvoidBack = true;
    double patrolPauseSec = 1.0;
 
    int destOff = 0;
    int missionOff = 0;
    int mission = 2;
    bool write = false;
    double intervalSec = 0.4;
};
 
static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
 
static bool LoadCfg(Cfg& c) {
    std::string path = g_dir + "\\AutoCrate_config.ini";
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        Log("读不到配置文件 %s", path.c_str());
        return false;
    }
    std::string text;
    char line[1024];
    while (std::fgets(line, sizeof(line), f)) text += line;
    std::fclose(f);
 
    std::map<std::string, std::string> kv;
    std::string section;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string raw = text.substr(pos, eol - pos);
        pos = eol + 1;
        std::string s = Trim(raw);
        if (s.empty() || s[0] == ';' || s[0] == '#') continue;
        if (s[0] == '[') {
            size_t rb = s.find(']');
            if (rb != std::string::npos) section = Trim(s.substr(1, rb - 1));
            continue;
        }
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        std::string k = Trim(s.substr(0, eq));
        std::string v = s.substr(eq + 1);
        size_t cut = v.find_first_of(";#");
        if (cut != std::string::npos) v = v.substr(0, cut);
        for (char& ch : k)
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        kv[section + "." + k] = Trim(v);
    }
 
    auto num = [&](const char* key, long def) -> long {
        auto it = kv.find(key);
        if (it == kv.end() || it->second.empty()) return def;
        return std::strtol(it->second.c_str(), nullptr, 0);
    };
    auto dbl = [&](const char* key, double def) -> double {
        auto it = kv.find(key);
        if (it == kv.end() || it->second.empty()) return def;
        return std::strtod(it->second.c_str(), nullptr);
    };
    auto flag = [&](const char* key, bool def) -> bool {
        auto it = kv.find(key);
        if (it == kv.end() || it->second.empty()) return def;
        std::string v = it->second;
        for (char& ch : v)
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        return v == "1" || v == "true" || v == "yes" || v == "on";
    };
    auto str = [&](const char* key, const char* def) -> std::string {
        auto it = kv.find(key);
        return (it == kv.end() || it->second.empty()) ? def : it->second;
    };
 
    c.base = (std::uint32_t)num("game.base", (long)c.base);
    c.nextOff = (int)num("game.next_off", c.nextOff);
    c.cellOff = (int)num("game.cell_off", c.cellOff);
    std::string cm = str("game.cell_mode", "packed");
    c.cellMode = cm == "bytes" ? kBytes : (cm == "pair" ? kPair : kPacked);
    c.nodeSize = (int)num("game.node_size", c.nodeSize);
    c.maxNodes = (int)num("game.max_nodes", c.maxNodes);
 
    c.tankAddr = (std::uint32_t)num("tank.addr", (long)c.tankAddr);
    c.offX = (int)num("tank.off_x", c.offX);
    c.offY = (int)num("tank.off_y", c.offY);
 
    c.radius = (int)num("search.radius", c.radius);
    std::string mt = str("search.metric", "chebyshev");
    c.metric = mt == "manhattan" ? kManhattan : (mt == "euclid" ? kEuclid : kCheb);
 
    std::string od = str("pick.order", "nearest");
    c.order = od == "list" ? 1 : 0;
    c.timeoutSec = dbl("pick.timeout", c.timeoutSec);
    c.reissueSec = dbl("pick.reissue", c.reissueSec);
    c.blackTtlSec = dbl("pick.black_ttl", c.blackTtlSec);
 
    c.patrolEnable = flag("patrol.enable", c.patrolEnable);
    c.patrolDir = str("patrol.dir", "random");
    c.patrolSteps = (int)num("patrol.steps", c.patrolSteps);
    c.patrolSpeed = dbl("patrol.speed", c.patrolSpeed);
    c.patrolAvoidBack = flag("patrol.avoid_backtrack", c.patrolAvoidBack);
    c.patrolPauseSec = dbl("patrol.pause", c.patrolPauseSec);
 
    c.destOff = (int)num("exec.dest_off", c.destOff);
    c.missionOff = (int)num("exec.mission_off", c.missionOff);
    c.mission = (int)num("exec.mission", c.mission);
    c.write = flag("exec.write", c.write);
    c.intervalSec = dbl("exec.interval", c.intervalSec);
 
    if (c.radius < 0) c.radius = 0;
    if (c.intervalSec < 0.05) c.intervalSec = 0.05;
    return true;
}
 
// ============================================================
// 箱子表（走 .syhks00 同款的“指针槽 → 链表”）
// ============================================================
 
struct Crate {
    std::uint32_t addr = 0;
    int cell = -1;
};
 
static bool ReadCrates(const Cfg& c, std::vector<Crate>& out, std::string& reason) {
    out.clear();
    std::uint32_t head = 0;
    if (!SafeRead32(c.base, &head)) {
        reason = "指针槽不可读";
        return false;
    }
    std::map<std::uint32_t, bool> seen;
    for (int i = 0; i < c.maxNodes; ++i) {
        if (head == 0) {
            reason = "next=0";
            return true;
        }
        if (head < 0x00010000u || head > 0x7FFEFFFFu) {
            reason = "next 非指针";
            return true;
        }
        if (seen.count(head)) {
            reason = "出现环";
            return true;
        }
        seen[head] = true;
 
        std::uint32_t cellRaw = 0;
        if (c.cellMode == kPacked) {
            if (!SafeRead32(head + (std::uint32_t)c.cellOff, &cellRaw)) {
                reason = "节点不可读";
                return true;
            }
            out.push_back(Crate{head, (int)cellRaw});
        } else if (c.cellMode == kBytes) {
            if (!SafeRead32(head + (std::uint32_t)c.cellOff, &cellRaw)) {
                reason = "节点不可读";
                return true;
            }
            int x = cellRaw & 0xFF;
            int y = (cellRaw >> 8) & 0xFF;
            out.push_back(Crate{head, XyCell(x, y)});
        } else {
            std::uint32_t xr = 0, yr = 0;
            if (!SafeRead32(head + (std::uint32_t)c.cellOff, &xr) ||
                !SafeRead32(head + (std::uint32_t)c.cellOff + 4, &yr)) {
                reason = "节点不可读";
                return true;
            }
            out.push_back(Crate{head, XyCell((int)xr, (int)yr)});
        }
 
        std::uint32_t next = 0;
        if (!SafeRead32(head + (std::uint32_t)c.nextOff, &next)) {
            reason = "next 不可读";
            return true;
        }
        head = next;
    }
    reason = "达到上限";
    return true;
}
 
// ============================================================
// 决策（与 exe 版同口径，纯函数便于替换）
// ============================================================
 
static double Dist(Pos a, Pos b, Metric m) {
    int dx = std::abs(a.first - b.first);
    int dy = std::abs(a.second - b.second);
    if (m == kManhattan) return (double)(dx + dy);
    if (m == kEuclid) return std::sqrt((double)(dx * dx + dy * dy));
    return (double)(dx > dy ? dx : dy);
}
 
static const std::map<std::string, Pos>& Dirs() {
    static const std::map<std::string, Pos> d = {
        {"n", {0, -1}},  {"s", {0, 1}},    {"e", {1, 0}},   {"w", {-1, 0}},
        {"ne", {1, -1}}, {"nw", {-1, -1}}, {"se", {1, 1}},   {"sw", {-1, 1}},
    };
    return d;
}
 
static std::string DirName(Pos d) {
    for (const auto& kv : Dirs())
        if (kv.second == d) return kv.first;
    return "?";
}
 
static Pos PickPatrolDir(const std::string& cfgDir, const Pos* lastDir, bool avoidBack) {
    auto it = Dirs().find(cfgDir);
    if (it != Dirs().end()) return it->second;
    std::vector<Pos> names;
    for (const auto& kv : Dirs()) names.push_back(kv.second);
    if (avoidBack && lastDir) {
        std::vector<Pos> filtered;
        for (const Pos& p : names)
            if (p != Pos(-lastDir->first, -lastDir->second)) filtered.push_back(p);
        if (!filtered.empty()) names = filtered;
    }
    return names[std::rand() % names.size()];
}
 
static bool PatrolTarget(Pos pos, Pos dir, int steps, Pos& out, Pos& outDir) {
    Pos cur = dir;
    for (int t = 0; t < 8; ++t) {
        int sx = pos.first + cur.first * steps;
        int sy = pos.second + cur.second * steps;
        if (sx < 0) sx = 0;
        if (sx > kCellW - 1) sx = kCellW - 1;
        if (sy < 0) sy = 0;
        if (sy > kCellW - 1) sy = kCellW - 1;
        if (sx != pos.first || sy != pos.second) {
            out = Pos(sx, sy);
            outDir = cur;
            return true;
        }
        const auto& all = Dirs();
        auto it = all.begin();
        std::advance(it, std::rand() % all.size());
        cur = it->second;
    }
    return false;
}
 
// ============================================================
// 下发移动（进程内直接写字段；write=false 时只看不动）
// ============================================================
 
static bool SendMove(const Cfg& c, Pos xy) {
    if (!c.write) return false;
    if (!c.tankAddr || !c.destOff) return false;
    if (!SafeWrite32(c.tankAddr + (std::uint32_t)c.destOff,
                     (std::uint32_t)XyCell(xy.first, xy.second)))
        return false;
    if (c.missionOff) SafeWrite32(c.tankAddr + (std::uint32_t)c.missionOff, (std::uint32_t)c.mission);
    return true;
}
 
// ============================================================
// 主循环（在工作线程里跑，不碰游戏主线程）
// ============================================================
 
struct TargetState {
    bool active = false;
    std::uint32_t addr = 0;
    Pos xy{0, 0};
    DWORD started = 0;
    DWORD lastIssue = 0;
};
 
struct PatrolState {
    bool active = false;
    Pos xy{0, 0};
    DWORD started = 0;
    DWORD eta = 0;
    DWORD lastIssue = 0;
};
 
struct BotState {
    TargetState target;
    PatrolState patrol;
    std::map<std::uint32_t, DWORD> blacklist;
    Pos lastPos{20, 20};
    bool hasLastDir = false;
    Pos lastDir{0, 0};
    int picked = 0, timeouts = 0, issued = 0, patrols = 0;
};
 
static bool ReadTankPos(const Cfg& c, Pos& out) {
    if (!c.tankAddr) return false;
    std::uint32_t xr = 0, yr = 0;
    if (!SafeRead32(c.tankAddr + (std::uint32_t)c.offX, &xr)) return false;
    if (!SafeRead32(c.tankAddr + (std::uint32_t)c.offY, &yr)) return false;
    Pos p(LeptonToCell(xr), LeptonToCell(yr));
    if (!ValidXy(p)) return false;
    out = p;
    return true;
}
 
static void Tick(const Cfg& c, BotState& st) {
    const DWORD now = GetTickCount();
 
    Pos livePos{0, 0};
    const bool live = ReadTankPos(c, livePos);
    const Pos pos = live ? livePos : st.lastPos;
 
    std::vector<Crate> crates;
    std::string reason;
    ReadCrates(c, crates, reason);
 
    // 1) 有目标：等箱子消失 / 超时拉黑 / 定期重发
    if (st.target.active) {
        bool alive = false;
        for (const Crate& cr : crates)
            if (cr.addr == st.target.addr) {
                alive = true;
                break;
            }
        if (!alive) {
            ++st.picked;
            st.lastPos = st.target.xy;
            st.target.active = false;
            Log("成功：箱子 0x%08X 已消失，位置更新 %d,%d（累计 %d）", st.target.addr,
                st.target.xy.first, st.target.xy.second, st.picked);
            return;
        }
        if ((now - st.target.started) > (DWORD)(c.timeoutSec * 1000)) {
            st.blacklist[st.target.addr] = now + (DWORD)(c.blackTtlSec * 1000);
            ++st.timeouts;
            st.target.active = false;
            Log("超时：0x%08X 拉黑 %.0f 秒", st.target.addr, c.blackTtlSec);
            return;
        }
        if (c.reissueSec > 0 && (now - st.target.lastIssue) >= (DWORD)(c.reissueSec * 1000)) {
            SendMove(c, st.target.xy);
            st.target.lastIssue = now;
            ++st.issued;
            Log("重发 → %d,%d", st.target.xy.first, st.target.xy.second);
        }
        return;
    }
 
    // 2) 半径内找箱子
    std::vector<Crate> cands;
    for (const Crate& cr : crates) {
        if (cr.cell < 0) continue;
        Pos p = CellXy(cr.cell);
        if (!ValidXy(p)) continue;
        if (Dist(p, pos, c.metric) <= (double)c.radius) {
            auto it = st.blacklist.find(cr.addr);
            if (it == st.blacklist.end() || it->second <= now) cands.push_back(cr);
        }
    }
    if (!cands.empty()) {
        if (c.order == 0) {
            std::sort(cands.begin(), cands.end(), [&](const Crate& a, const Crate& b) {
                double da = Dist(CellXy(a.cell), pos, c.metric);
                double db = Dist(CellXy(b.cell), pos, c.metric);
                if (da != db) return da < db;
                return a.cell < b.cell;
            });
        }
        const Crate& first = cands[0];
        const Pos xy = CellXy(first.cell);
        const bool ok = SendMove(c, xy);
        ++st.issued;
        st.target.active = true;
        st.target.addr = first.addr;
        st.target.xy = xy;
        st.target.started = now;
        st.target.lastIssue = now;
        st.patrol.active = false;
        Log("下达：0x%08X cell=%d → %d,%d 距离 %.1f（半径内 %d 个）%s", first.addr, first.cell,
            xy.first, xy.second, Dist(xy, pos, c.metric), (int)cands.size(),
            ok ? "" : " [write=false，未实际下发]");
        return;
    }
 
    // 3) 巡逻
    if (!c.patrolEnable) {
        if (!st.patrol.active) Log("半径 %d 格内无箱子，巡逻已关闭", c.radius);
        return;
    }
    if (st.patrol.active) {
        const bool arrived =
            (live && Dist(pos, st.patrol.xy, kCheb) <= 1.0) ||
            ((now - st.patrol.started) >= st.patrol.eta);
        if (arrived) {
            st.lastPos = st.patrol.xy;
            st.patrol.active = false;
            Log("巡逻到点 %d,%d", st.patrol.xy.first, st.patrol.xy.second);
            return;
        }
        if (c.reissueSec > 0 &&
            (now - st.patrol.lastIssue) >= (DWORD)(c.reissueSec * 1500)) {
            SendMove(c, st.patrol.xy);
            st.patrol.lastIssue = now;
            ++st.issued;
        }
        return;
    }
 
    const Pos dir = PickPatrolDir(c.patrolDir, st.hasLastDir ? &st.lastDir : nullptr,
                                  c.patrolAvoidBack);
    Pos pt{0, 0}, outDir{0, 0};
    if (!PatrolTarget(pos, dir, c.patrolSteps, pt, outDir)) {
        Log("四周都被地图边界挡住（%d,%d），原地等箱子", pos.first, pos.second);
        return;
    }
    const bool ok = SendMove(c, pt);
    ++st.issued;
    ++st.patrols;
    const double dist = Dist(pt, pos, kManhattan);
    const double etaSec = c.patrolSpeed > 0 ? dist / c.patrolSpeed * 1.6 + 2.0 : dist * 3.0;
    st.patrol.active = true;
    st.patrol.xy = pt;
    st.patrol.started = now;
    st.patrol.eta = (DWORD)(etaSec * 1000);
    st.patrol.lastIssue = now;
    st.lastDir = outDir;
    st.hasLastDir = true;
    Log("巡逻：半径 %d 内无箱子 → 向 %s 前进 %d 格 → %d,%d（预计 %.0f 秒）%s", c.radius,
        DirName(outDir).c_str(), (int)dist, pt.first, pt.second, etaSec,
        ok ? "" : " [write=false，未实际下发]");
}
 
// ============================================================
// 工作线程
// ============================================================
 
static bool HotkeyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
 
static DWORD WINAPI BotThread(LPVOID) {
    char modulePath[MAX_PATH] = {0};
    GetModuleFileNameA(g_hinst, modulePath, MAX_PATH);
    std::string p(modulePath);
    size_t slash = p.find_last_of("\\/");
    g_dir = (slash == std::string::npos) ? "." : p.substr(0, slash);
 
    std::string logPath = g_dir + "\\AutoCrateHook.log";
    g_logFile = std::fopen(logPath.c_str(), "ab");
 
    Cfg cfg;
    if (!LoadCfg(cfg)) {
        Log("配置读取失败，线程退出（DLL 仍留在进程内）");
        if (g_logFile) std::fclose(g_logFile);
        g_logFile = nullptr;
        return 1;
    }
 
    Log("已启动：半径 %d 格（%s），顺序 %s，巡逻 %s，写出 %s", cfg.radius,
        cfg.metric == kCheb ? "chebyshev" : (cfg.metric == kManhattan ? "manhattan" : "euclid"),
        cfg.order == 0 ? "nearest" : "list", cfg.patrolEnable ? "开" : "关",
        cfg.write ? "开" : "关（只看不动）");
    Log("坦克对象 0x%08X，箱子指针槽 0x%08X。F9 暂停/继续，F10 退出。", cfg.tankAddr, cfg.base);
 
    BotState st;
    bool f9Pressed = false, f10Pressed = false;
    while (InterlockedCompareExchange(&g_stop, 0, 0) == 0) {
        // 热键（边沿触发：一直按住不会连发）
        const bool f9 = HotkeyDown(VK_F9);
        if (f9 && !f9Pressed) {
            LONG now = InterlockedCompareExchange(&g_paused, 0, 0);
            InterlockedExchange(&g_paused, now ? 0 : 1);
            Log(now ? "继续" : "暂停");
        }
        f9Pressed = f9;
 
        const bool f10 = HotkeyDown(VK_F10);
        if (f10 && !f10Pressed) {
            Log("F10，线程退出");
            break;
        }
        f10Pressed = f10;
 
        if (InterlockedCompareExchange(&g_paused, 0, 0) == 0) {
            // 不用 __try 包住 Tick：MSVC 下含 C++ 对象的函数不能用 __try
            // （会报 C2712）。读写的安全性由 SafeRead32 / SafeWrite32 内部保证。
            Tick(cfg, st);
        }
        Sleep((DWORD)(cfg.intervalSec * 1000.0));
    }
 
    Log("结束：捡到 %d 个，超时 %d 次，下达 %d 条，巡逻 %d 次", st.picked, st.timeouts,
        st.issued, st.patrols);
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    return 0;
}
 
// ============================================================
// DllMain：只起线程，绝不在加载器锁里干活
// ============================================================
 
BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
        g_thread = CreateThread(nullptr, 0, BotThread, nullptr, 0, nullptr);
        if (!g_thread) {
            OutputDebugStringA("[AutoCrateHook] CreateThread 失败，DLL 不做任何事\n");
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        InterlockedExchange(&g_stop, 1);
        if (g_thread) {
            WaitForSingleObject(g_thread, 2000);
            CloseHandle(g_thread);
            g_thread = nullptr;
        }
    }
    return TRUE;
}
 
// ============================================================
// 可选导出：Syringe 握手
//
// 默认不导出（不实现也能被加载）。要启用就把下面的 #if 0 改成 #if 1，
// 并先确认你手上 Syringe.h 的 SyringeHandshakeInfo 字段顺序。
// ============================================================
#if 0
extern "C" __declspec(dllexport) HRESULT __stdcall SyringeHandshake(void* infoRaw) {
    auto* info = reinterpret_cast<syringe::SyringeHandshakeInfo*>(infoRaw);
    if (!info) return E_POINTER;
    info->version = 0x00010000;  // 版本号，随便定，加载器只用于显示
    if (info->message && info->cchMessage >= 8) {
        const char kMsg[] = "AutoCrateHook";
        size_t n = sizeof(kMsg) < info->cchMessage ? sizeof(kMsg) : info->cchMessage;
        std::memcpy(info->message, kMsg, n);
        info->message[info->cchMessage - 1] = '\0';
    }
    return S_OK;
}
#endif
 
// 显式引用空声明，避免被链接器丢弃。
// 必须带 __declspec(dllexport)：这个函数没有任何调用者，Release 的 /OPT:REF
// 会把它整条裁掉；一旦被裁掉，.def 里再指向它就会报 LNK2001。
extern "C" __declspec(dllexport) void AutoCrateHook_keep_decl() {
    (void)&g_empty_hook_decl;
}
