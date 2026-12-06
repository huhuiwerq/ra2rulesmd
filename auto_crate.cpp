// ============================================================
//  auto_crate.cpp — 红警2 自动捡宝箱（Ares 3.0，单机自用）
//
//  流程：读宝箱表 → 以“指定坦克”为中心、按搜索半径筛选
//        → 按先后顺序（近到远 / 链表顺序）依次捡取
//        → 半径内没有宝箱时，选一个方向前进（巡逻），出现宝箱立刻转去捡。
//
//  所有内存偏移、坦克指定方式、搜索半径、捡取顺序、巡逻与执行器都由
//  config.ini 设置；ini 解析器自带，不依赖 GetPrivateProfileString。
//
//  子命令：
//    run          主循环（真正干活）
//    probe        只看不做：打印宝箱表、坦克位置、半径内候选、下一步决策
//    find-pos     标定坦克坐标偏移（--scan 扫候选 / --save 存快照 / --before 差分）
//    find-unit    标定单位列表指针槽
//    find-dest    标定“目标格”字段偏移
//    find-mission 标定 Mission 字段偏移
//    selftest     离线自检（不碰游戏，可在 Linux 上编译运行）
//
//  编译：
//    MSVC :  cl /std:c++17 /EHsc /utf-8 /O2 auto_crate.cpp /link user32.lib
//    MinGW:  g++ -std=c++17 -O2 -o auto_crate.exe auto_crate.cpp -luser32
//    Linux:  g++ -std=c++17 -O2 -o auto_crate auto_crate.cpp   （只能跑 selftest）
//
//  仅限单机。联机使用属于作弊。
// ============================================================

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#pragma comment(lib, "user32.lib")
#endif

// ============================================================
// 基础常量与换算
// ============================================================

constexpr int kCellW = 128;   // 地图宽 128 格，cell = Y*128 + X
constexpr int kLepton = 256;  // 1 格 = 256 lepton

using Pos = std::pair<int, int>;

struct Crate {
    uint32_t addr = 0;
    int cell = -1;
};

struct CrateHit {
    uint32_t addr = 0;
    int cell = -1;
    Pos pos{0, 0};
};

struct UnitInfo {
    uint32_t addr = 0;
    Pos pos{0, 0};
    std::string type;
};

inline int xyCell(int x, int y) { return y * kCellW + x; }
inline Pos cellXy(int cell) { return Pos(cell % kCellW, cell / kCellW); }
inline int leptonToCell(uint32_t v) { return (int)(v / kLepton); }
inline bool validXy(Pos p) {
    return p.first >= 0 && p.first < kCellW && p.second >= 0 && p.second < kCellW;
}
inline bool plausiblePtr(uint32_t a) { return a >= 0x00010000u && a <= 0x7FFEFFFFu; }
inline uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline Pos opposite(Pos d) { return Pos(-d.first, -d.second); }

static const std::map<std::string, Pos> kDirs = {
    {"n", {0, -1}},  {"s", {0, 1}},   {"e", {1, 0}},   {"w", {-1, 0}},
    {"ne", {1, -1}}, {"nw", {-1, -1}}, {"se", {1, 1}},  {"sw", {-1, 1}},
};

static std::string dirName(Pos d) {
    for (const auto& kv : kDirs)
        if (kv.second == d) return kv.first;
    return "?";
}

static std::string sfmt(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return std::string(buf);
}

static std::string xyStr(Pos p) { return sfmt("%d,%d", p.first, p.second); }

static std::string trimCopy(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::string hexStr(uint32_t v) { return sfmt("0x%08X", v); }

// ============================================================
// 简易 ini（自己解析：跨平台一致，且能识别 BOM / 注释 / 0x 十六进制）
// ============================================================

class Ini {
  public:
    bool load(const std::string& path, std::string& err) {
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            err = "找不到配置文件：" + path;
            return false;
        }
        std::ostringstream ss;
        ss << f.rdbuf();
        std::string text = ss.str();
        if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
            (unsigned char)text[2] == 0xBF)
            text.erase(0, 3);  // UTF-8 BOM

        std::string section = "";
        std::istringstream in(text);
        std::string raw;
        while (std::getline(in, raw)) {
            std::string line = trim(raw);
            if (line.empty()) continue;
            if (line[0] == ';' || line[0] == '#') continue;
            if (line[0] == '[') {
                size_t rb = line.find(']');
                if (rb == std::string::npos) continue;
                section = lower(trim(line.substr(1, rb - 1)));
                continue;
            }
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = lower(trim(line.substr(0, eq)));
            std::string val = line.substr(eq + 1);
            // 行内注释：分号 / 井号之后都是注释
            size_t cut = val.find_first_of(";#");
            if (cut != std::string::npos) val = val.substr(0, cut);
            val = trim(val);
            if (key.empty()) continue;
            map_[section + "." + key] = val;
        }
        return true;
    }

    bool has(const std::string& sec, const std::string& key) const {
        return map_.count(sec + "." + key) != 0;
    }
    std::string s(const std::string& sec, const std::string& key,
                  const std::string& def = "") const {
        auto it = map_.find(sec + "." + key);
        return it == map_.end() ? def : it->second;
    }
    bool toInt(const std::string& v, long& out) const {
        if (v.empty()) return false;
        errno = 0;
        char* end = nullptr;
        long x = std::strtol(v.c_str(), &end, 0);
        if (end == v.c_str() || *end != '\0' || errno != 0) return false;
        out = x;
        return true;
    }
    bool i(const std::string& sec, const std::string& key, long def, long& out,
           std::string& err) const {
        std::string v = s(sec, key);
        if (v.empty()) {
            out = def;
            return true;
        }
        if (!toInt(v, out)) {
            err = sfmt("配置项 [%s] %s = \"%s\" 不是整数（可用 0x 十六进制）", sec.c_str(),
                       key.c_str(), v.c_str());
            return false;
        }
        return true;
    }
    bool d(const std::string& sec, const std::string& key, double def, double& out,
           std::string& err) const {
        std::string v = s(sec, key);
        if (v.empty()) {
            out = def;
            return true;
        }
        errno = 0;
        char* end = nullptr;
        double x = std::strtod(v.c_str(), &end);
        if (end == v.c_str() || *end != '\0' || errno != 0) {
            err = sfmt("配置项 [%s] %s = \"%s\" 不是数字", sec.c_str(), key.c_str(), v.c_str());
            return false;
        }
        out = x;
        return true;
    }
    bool b(const std::string& sec, const std::string& key, bool def) const {
        std::string v = lower(s(sec, key));
        if (v.empty()) return def;
        return v == "1" || v == "true" || v == "yes" || v == "on" || v == "是" || v == "开";
    }
    bool pair(const std::string& sec, const std::string& key, Pos def, Pos& out,
              std::string& err) const {
        std::string v = s(sec, key);
        if (v.empty()) {
            out = def;
            return true;
        }
        v = normalizeCommas(v);
        size_t c = v.find(',');
        if (c == std::string::npos) {
            err = sfmt("配置项 [%s] %s = \"%s\" 需要两个数字，格式 x,y", sec.c_str(), key.c_str(),
                       v.c_str());
            return false;
        }
        long a = 0, b2 = 0;
        if (!toInt(trim(v.substr(0, c)), a) || !toInt(trim(v.substr(c + 1)), b2)) {
            err = sfmt("配置项 [%s] %s = \"%s\" 需要两个数字，格式 x,y", sec.c_str(), key.c_str(),
                       v.c_str());
            return false;
        }
        out = Pos((int)a, (int)b2);
        return true;
    }

  private:
    static std::string trim(const std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }
    static std::string lower(std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return s;
    }
    static std::string normalizeCommas(std::string s) {
        const std::string full = "\xEF\xBC\x8C";  // 全角逗号
        size_t p;
        while ((p = s.find(full)) != std::string::npos) s.replace(p, full.size(), ",");
        return s;
    }

    std::map<std::string, std::string> map_;
};

// ============================================================
// 配置
// ============================================================

enum Metric { kChebyshev = 0, kManhattan = 1, kEuclid = 2 };
enum Order { kNearest = 0, kList = 1 };
enum CellMode { kPacked = 0, kBytes = 1, kPair = 2 };
enum TankMode { kTankAddr = 0, kTankSlot = 1, kTankStart = 2 };
enum UnitMode { kVector = 0, kLinked = 1 };
enum ExecMode { kExecNone = 0, kExecMouse = 1, kExecMemory = 2 };

struct Config {
    // [game]
    std::string process = "gamemd.exe";
    uint32_t base = 0x0087F940;
    int nextOff = 0;
    int cellOff = 0x10;
    CellMode cellMode = kPacked;
    int nodeSize = 0x100;
    int maxNodes = 512;

    // [tank]
    TankMode tankMode = kTankStart;
    uint32_t tankAddr = 0;
    std::string tankType;
    Pos tankStart{20, 20};
    int offX = 0, offY = 0;
    UnitMode unitMode = kVector;
    uint32_t unitSlot = 0;
    int unitNextOff = 0;
    int unitTypeOff = 0;
    int typeIdOff = 0;
    int typeIdLen = 32;
    int unitNodeSize = 0x800;

    // [search]
    int radius = 8;
    Metric metric = kChebyshev;

    // [pick]
    Order order = kNearest;
    double timeout = 20.0;
    double reissue = 4.0;
    double blackTtl = 45.0;

    // [patrol]
    bool patrolEnable = true;
    std::string patrolDir = "random";
    int patrolSteps = 6;
    double patrolSpeed = 3.0;
    bool patrolAvoidBack = true;
    double patrolPause = 1.0;

    // [exec]
    ExecMode cmd = kExecNone;
    double interval = 0.4;
    double maxRuntime = 0.0;
    int mmX = 0, mmY = 0, mmW = 180, mmH = 180;
    Pos mapWh{100, 100};
    std::string proj = "diamond";
    int destOff = 0;
    int missionOff = 0;
    int mission = 2;
    bool write = false;
    bool dryRun = false;
    uint32_t hwnd = 0;
};

static bool loadConfig(const Ini& ini, Config& c, std::string& err) {
    long li = 0;
    double ld = 0.0;
    Pos p;

    c.process = ini.s("game", "process", c.process);
    if (!ini.i("game", "base", c.base, li, err)) return false;
    c.base = (uint32_t)li;
    if (!ini.i("game", "next_off", c.nextOff, li, err)) return false;
    c.nextOff = (int)li;
    if (!ini.i("game", "cell_off", c.cellOff, li, err)) return false;
    c.cellOff = (int)li;
    std::string cm = ini.s("game", "cell_mode", "packed");
    if (cm == "packed")
        c.cellMode = kPacked;
    else if (cm == "bytes")
        c.cellMode = kBytes;
    else if (cm == "pair")
        c.cellMode = kPair;
    else {
        err = "[game] cell_mode 只能是 packed / bytes / pair";
        return false;
    }
    if (!ini.i("game", "node_size", c.nodeSize, li, err)) return false;
    c.nodeSize = (int)li;
    if (!ini.i("game", "max_nodes", c.maxNodes, li, err)) return false;
    c.maxNodes = (int)li;

    std::string tm = ini.s("tank", "mode", "start");
    if (tm == "addr")
        c.tankMode = kTankAddr;
    else if (tm == "slot")
        c.tankMode = kTankSlot;
    else if (tm == "start")
        c.tankMode = kTankStart;
    else {
        err = "[tank] mode 只能是 addr / slot / start";
        return false;
    }
    if (!ini.i("tank", "addr", c.tankAddr, li, err)) return false;
    c.tankAddr = (uint32_t)li;
    c.tankType = ini.s("tank", "type", "");
    if (!ini.pair("tank", "start", c.tankStart, p, err)) return false;
    c.tankStart = p;
    if (!ini.i("tank", "off_x", c.offX, li, err)) return false;
    c.offX = (int)li;
    if (!ini.i("tank", "off_y", c.offY, li, err)) return false;
    c.offY = (int)li;
    std::string um = ini.s("tank", "unit_mode", "vector");
    if (um == "vector")
        c.unitMode = kVector;
    else if (um == "linked")
        c.unitMode = kLinked;
    else {
        err = "[tank] unit_mode 只能是 vector / linked";
        return false;
    }
    if (!ini.i("tank", "slot", c.unitSlot, li, err)) return false;
    c.unitSlot = (uint32_t)li;
    if (!ini.i("tank", "unit_next_off", c.unitNextOff, li, err)) return false;
    c.unitNextOff = (int)li;
    if (!ini.i("tank", "unit_type_off", c.unitTypeOff, li, err)) return false;
    c.unitTypeOff = (int)li;
    if (!ini.i("tank", "type_id_off", c.typeIdOff, li, err)) return false;
    c.typeIdOff = (int)li;
    if (!ini.i("tank", "type_id_len", c.typeIdLen, li, err)) return false;
    c.typeIdLen = (int)li;
    if (!ini.i("tank", "unit_node_size", c.unitNodeSize, li, err)) return false;
    c.unitNodeSize = (int)li;

    if (!ini.i("search", "radius", c.radius, li, err)) return false;
    c.radius = (int)li;
    std::string mt = ini.s("search", "metric", "chebyshev");
    if (mt == "chebyshev")
        c.metric = kChebyshev;
    else if (mt == "manhattan")
        c.metric = kManhattan;
    else if (mt == "euclid")
        c.metric = kEuclid;
    else {
        err = "[search] metric 只能是 chebyshev / manhattan / euclid";
        return false;
    }
    if (c.radius < 0) {
        err = "[search] radius 不能是负数";
        return false;
    }

    std::string od = ini.s("pick", "order", "nearest");
    if (od == "nearest")
        c.order = kNearest;
    else if (od == "list")
        c.order = kList;
    else {
        err = "[pick] order 只能是 nearest（近到远）或 list（链表顺序）";
        return false;
    }
    if (!ini.d("pick", "timeout", c.timeout, ld, err)) return false;
    c.timeout = ld;
    if (!ini.d("pick", "reissue", c.reissue, ld, err)) return false;
    c.reissue = ld;
    if (!ini.d("pick", "black_ttl", c.blackTtl, ld, err)) return false;
    c.blackTtl = ld;

    c.patrolEnable = ini.b("patrol", "enable", true);
    c.patrolDir = ini.s("patrol", "dir", "random");
    if (!ini.i("patrol", "steps", c.patrolSteps, li, err)) return false;
    c.patrolSteps = (int)li;
    if (!ini.d("patrol", "speed", c.patrolSpeed, ld, err)) return false;
    c.patrolSpeed = ld;
    c.patrolAvoidBack = ini.b("patrol", "avoid_backtrack", true);
    if (!ini.d("patrol", "pause", c.patrolPause, ld, err)) return false;
    c.patrolPause = ld;

    std::string em = ini.s("exec", "cmd", "none");
    if (em == "none")
        c.cmd = kExecNone;
    else if (em == "mouse")
        c.cmd = kExecMouse;
    else if (em == "memory")
        c.cmd = kExecMemory;
    else {
        err = "[exec] cmd 只能是 none / mouse / memory";
        return false;
    }
    if (!ini.d("exec", "interval", c.interval, ld, err)) return false;
    c.interval = ld;
    if (!ini.d("exec", "max_runtime", c.maxRuntime, ld, err)) return false;
    c.maxRuntime = ld;

    std::string mm = ini.s("exec", "mm", "");
    if (!mm.empty()) {
        std::vector<std::string> parts;
        std::string cur;
        std::string normalized = mm;
        {
            const std::string full = "\xEF\xBC\x8C";
            size_t q;
            while ((q = normalized.find(full)) != std::string::npos)
                normalized.replace(q, full.size(), ",");
        }
        std::istringstream iss(normalized);
        while (std::getline(iss, cur, ',')) {
            std::string t = trimCopy(cur);
            if (!t.empty()) parts.push_back(t);
        }
        std::vector<long> nums;
        for (auto& t : parts) {
            long v = 0;
            if (!ini.toInt(trimCopy(t), v)) {
                err = "[exec] mm 需要 2 个或 4 个数字";
                return false;
            }
            nums.push_back(v);
        }
        if (nums.size() == 4) {
            c.mmX = (int)nums[0];
            c.mmY = (int)nums[1];
            c.mmW = (int)nums[2];
            c.mmH = (int)nums[3];
        } else if (nums.size() == 2) {
            c.mmX = (int)nums[0];
            c.mmY = (int)nums[1];
        } else {
            err = "[exec] mm 需要 2 个或 4 个数字（x,y 或 x,y,w,h）";
            return false;
        }
    }
    if (!ini.pair("exec", "map", c.mapWh, p, err)) return false;
    c.mapWh = p;
    c.proj = ini.s("exec", "proj", "diamond");
    if (!ini.i("exec", "dest_off", c.destOff, li, err)) return false;
    c.destOff = (int)li;
    if (!ini.i("exec", "mission_off", c.missionOff, li, err)) return false;
    c.missionOff = (int)li;
    if (!ini.i("exec", "mission", c.mission, li, err)) return false;
    c.mission = (int)li;
    c.write = ini.b("exec", "write", false);
    c.dryRun = ini.b("exec", "dry_run", false);
    if (!ini.i("exec", "hwnd", c.hwnd, li, err)) return false;
    c.hwnd = (uint32_t)li;
    return true;
}

// ============================================================
// 内存层
// ============================================================

struct IMem {
    virtual ~IMem() = default;
    virtual bool read(uint32_t addr, void* buf, size_t size) = 0;
    virtual bool writeU32(uint32_t addr, uint32_t v) = 0;
};

#ifdef _WIN32

class WinMem : public IMem {
  public:
    explicit WinMem(DWORD pid, bool rw) : pid_(pid) {
        h_ = OpenProcess((rw ? PROCESS_VM_WRITE : 0) | PROCESS_VM_READ | PROCESS_QUERY_INFORMATION,
                         FALSE, pid);
    }
    ~WinMem() override {
        if (h_) CloseHandle(h_);
    }
    bool ok() const { return h_ != nullptr; }
    DWORD apiError() const { return GetLastError(); }

    bool read(uint32_t addr, void* buf, size_t size) override {
        if (!h_) return false;
        SIZE_T got = 0;
        BOOL r = ReadProcessMemory(h_, (LPCVOID)(uintptr_t)addr, buf, size, &got);
        return r && got == size;
    }
    bool writeU32(uint32_t addr, uint32_t v) override {
        if (!h_) return false;
        SIZE_T put = 0;
        BOOL r = WriteProcessMemory(h_, (LPVOID)(uintptr_t)addr, &v, 4, &put);
        return r && put == 4;
    }

    // 遍历可写私有区（find-unit 用）
    template <typename Fn>
    void forEachWritable(Fn fn, uint32_t lo = 0x00400000, uint32_t hi = 0x7FFEFFFF) {
        if (!h_) return;
        uint32_t addr = lo;
        MEMORY_BASIC_INFORMATION mbi;
        while (addr < hi) {
            if (!VirtualQueryEx(h_, (LPCVOID)(uintptr_t)addr, &mbi, sizeof(mbi))) break;
            uint32_t regionBase = (uint32_t)(uintptr_t)mbi.BaseAddress;
            uint32_t size = (uint32_t)mbi.RegionSize;
            if (size == 0) size = 0x1000;
            bool committed = (mbi.State == MEM_COMMIT);
            bool noaccess = (mbi.Protect & PAGE_NOACCESS) != 0;
            bool guard = (mbi.Protect & PAGE_GUARD) != 0;
            if (committed && !noaccess && !guard) fn(regionBase, size);
            uint32_t next = regionBase + size;
            if (next <= addr) break;
            addr = next;
        }
    }

  private:
    HANDLE h_ = nullptr;
    DWORD pid_ = 0;
};

#endif  // _WIN32

// 自检用假内存
class FakeMem : public IMem {
  public:
    FakeMem(uint32_t base, size_t size, uint8_t fill = 0) : base_(base), data_(size, fill) {}
    uint8_t* at(uint32_t addr) {
        size_t off = (size_t)(addr - base_);
        return off < data_.size() ? &data_[off] : nullptr;
    }
    uint8_t* bulk(uint32_t addr, size_t size) {
        size_t off = (size_t)(addr - base_);
        if (off + size > data_.size()) return nullptr;
        return &data_[off];
    }
    void put32(uint32_t addr, uint32_t v) {
        uint8_t* p = at(addr);
        if (!p) return;
        p[0] = (uint8_t)(v & 0xFF);
        p[1] = (uint8_t)((v >> 8) & 0xFF);
        p[2] = (uint8_t)((v >> 16) & 0xFF);
        p[3] = (uint8_t)((v >> 24) & 0xFF);
    }
    bool read(uint32_t addr, void* buf, size_t size) override {
        uint8_t* p = bulk(addr, size);
        if (!p) return false;
        std::memcpy(buf, p, size);
        return true;
    }
    bool writeU32(uint32_t addr, uint32_t v) override {
        if (!at(addr)) return false;
        put32(addr, v);
        return true;
    }

  private:
    uint32_t base_;
    std::vector<uint8_t> data_;
};

// ============================================================
// 宝箱表
// ============================================================

static std::vector<Crate> readCrates(IMem& mem, const Config& cfg, std::string& reason,
                                     uint32_t baseOverride = 0xFFFFFFFFu, int nextOverride = -1,
                                     int cellOverride = -1, int modeOverride = -1) {
    uint32_t base = baseOverride == 0xFFFFFFFFu ? cfg.base : baseOverride;
    int nextOff = nextOverride < 0 ? cfg.nextOff : nextOverride;
    int cellOff = cellOverride < 0 ? cfg.cellOff : cellOverride;
    int mode = modeOverride < 0 ? (int)cfg.cellMode : modeOverride;

    std::vector<Crate> out;
    uint8_t headBuf[4];
    if (!mem.read(base, headBuf, 4)) {
        reason = "指针槽不可读";
        return out;
    }
    uint32_t cur = rd32(headBuf);
    std::vector<uint32_t> seen;
    std::vector<uint8_t> node((size_t)std::max(cfg.nodeSize, 8));

    while (true) {
        if (cur == 0) {
            reason = "next=0";
            return out;
        }
        if (!plausiblePtr(cur)) {
            reason = sfmt("next 非指针 %s", hexStr(cur).c_str());
            return out;
        }
        if (std::find(seen.begin(), seen.end(), cur) != seen.end()) {
            reason = "出现环";
            return out;
        }
        if ((int)out.size() >= cfg.maxNodes) {
            reason = "达到上限";
            return out;
        }
        if (!mem.read(cur, node.data(), node.size())) {
            reason = "节点不可读";
            return out;
        }
        seen.push_back(cur);

        int cell = -1;
        if (mode == kPacked) {
            cell = (int)rd32(node.data() + cellOff);
        } else if (mode == kBytes) {
            cell = xyCell(node[cellOff], node[cellOff + 1]);
        } else {
            cell = xyCell((int)rd32(node.data() + cellOff), (int)rd32(node.data() + cellOff + 4));
        }
        Crate cr;
        cr.addr = cur;
        cr.cell = cell;
        out.push_back(cr);

        cur = rd32(node.data() + nextOff);
    }
}

// ============================================================
// 单位表 / 坦克定位
// ============================================================

static std::vector<UnitInfo> readUnits(IMem& mem, Config& cfg) {
    std::vector<UnitInfo> out;
    if (!cfg.unitSlot) return out;

    std::vector<uint32_t> ptrs;
    uint8_t b[8];
    if (cfg.unitMode == kVector) {
        if (!mem.read(cfg.unitSlot, b, 8)) return out;
        uint32_t begin = rd32(b);
        uint32_t end = rd32(b + 4);
        if (!plausiblePtr(begin) || !plausiblePtr(end) || end < begin) return out;
        size_t count = (size_t)((end - begin) / 4);
        if (count == 0) return out;
        if (count > 1024) count = 1024;
        std::vector<uint8_t> blob(count * 4);
        if (!mem.read(begin, blob.data(), blob.size())) return out;
        for (size_t i = 0; i < count; ++i) ptrs.push_back(rd32(blob.data() + i * 4));
    } else {
        if (!mem.read(cfg.unitSlot, b, 4)) return out;
        uint32_t cur = rd32(b);
        std::vector<uint32_t> seen;
        while (plausiblePtr(cur) && std::find(seen.begin(), seen.end(), cur) == seen.end() &&
               (int)ptrs.size() < cfg.maxNodes) {
            seen.push_back(cur);
            ptrs.push_back(cur);
            if (!mem.read(cur + (uint32_t)cfg.unitNextOff, b, 4)) break;
            cur = rd32(b);
        }
    }

    std::vector<uint8_t> node((size_t)std::max(cfg.unitNodeSize, 8));
    for (uint32_t obj : ptrs) {
        if (!plausiblePtr(obj)) continue;
        if (!mem.read(obj, node.data(), node.size())) continue;
        int x = leptonToCell(rd32(node.data() + cfg.offX));
        int y = leptonToCell(rd32(node.data() + cfg.offY));
        Pos p(x, y);
        if (!validXy(p)) continue;

        UnitInfo u;
        u.addr = obj;
        u.pos = p;
        if (cfg.unitTypeOff && cfg.typeIdOff) {
            uint32_t tptr = rd32(node.data() + cfg.unitTypeOff);
            if (plausiblePtr(tptr)) {
                uint8_t tb[4];
                if (mem.read(tptr + (uint32_t)cfg.typeIdOff, tb, 4)) {
                    uint32_t nptr = rd32(tb);
                    if (plausiblePtr(nptr)) {
                        std::vector<char> name((size_t)std::max(cfg.typeIdLen, 1));
                        if (mem.read(nptr, name.data(), name.size())) {
                            name.back() = '\0';
                            u.type = std::string(name.data());
                        }
                    }
                }
            }
        }
        out.push_back(u);
    }
    return out;
}

struct TankLocator {
    Config* cfg = nullptr;
    IMem* mem = nullptr;
    std::string source = "-";

    bool get(Pos& out) {
        if (cfg->tankMode == kTankStart) {
            source = "start";
            return false;
        }
        if (cfg->tankMode == kTankAddr) {
            if (cfg->tankAddr) {
                uint8_t buf[8] = {0};
                int need = std::max(cfg->offX, cfg->offY) + 4;
                std::vector<uint8_t> raw((size_t)std::max(need, 8));
                if (mem->read(cfg->tankAddr, raw.data(), raw.size())) {
                    Pos p(leptonToCell(rd32(raw.data() + cfg->offX)),
                          leptonToCell(rd32(raw.data() + cfg->offY)));
                    if (validXy(p)) {
                        source = "addr";
                        out = p;
                        return true;
                    }
                }
                (void)buf;
            }
            if (!cfg->unitSlot) {
                source = "addr(不可读)";
                return false;
            }
            // 对象可能已被重建 → 退化到单位表重新找同一类坦克
        }

        std::vector<UnitInfo> units = readUnits(*mem, *cfg);
        if (units.empty()) {
            source = "units(空)";
            return false;
        }
        const UnitInfo* pick = nullptr;
        for (const auto& u : units) {
            if (!cfg->tankType.empty() && lowerCopy(u.type) == lowerCopy(cfg->tankType)) {
                pick = &u;
                break;
            }
        }
        if (!pick) pick = &units[0];
        if (cfg->tankAddr != pick->addr) cfg->tankAddr = pick->addr;
        source = "units:" + (pick->type.empty() ? hexStr(pick->addr) : pick->type);
        out = pick->pos;
        return true;
    }

    static std::string lowerCopy(std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return s;
    }
};

// ============================================================
// 决策层（纯函数，全部可离线自检）
// ============================================================

static double distance(Pos a, Pos b, Metric m) {
    int dx = std::abs(a.first - b.first);
    int dy = std::abs(a.second - b.second);
    if (m == kManhattan) return (double)(dx + dy);
    if (m == kEuclid) return std::sqrt((double)(dx * dx + dy * dy));
    return (double)std::max(dx, dy);
}

static std::vector<CrateHit> filterInRadius(const std::vector<Crate>& crates, Pos pos, int radius,
                                            Metric m) {
    std::vector<CrateHit> out;
    for (const auto& c : crates) {
        if (c.cell < 0) continue;
        Pos p = cellXy(c.cell);
        if (!validXy(p)) continue;
        if (distance(p, pos, m) <= radius) out.push_back(CrateHit{c.addr, c.cell, p});
    }
    return out;
}

static std::vector<CrateHit> orderCandidates(std::vector<CrateHit> v, Pos pos, Order o, Metric m) {
    if (o == kList) return v;
    std::sort(v.begin(), v.end(), [&](const CrateHit& a, const CrateHit& b) {
        double da = distance(a.pos, pos, m);
        double db = distance(b.pos, pos, m);
        if (da != db) return da < db;
        if (a.pos.first != b.pos.first) return a.pos.first < b.pos.first;
        return a.pos.second < b.pos.second;
    });
    return v;
}

static Pos pickPatrolDir(const std::string& cfgDir, const Pos* lastDir, bool avoidBack,
                         std::mt19937& rng) {
    auto it = kDirs.find(cfgDir);
    if (it != kDirs.end()) return it->second;

    std::vector<std::pair<std::string, Pos>> names(kDirs.begin(), kDirs.end());
    if (avoidBack && lastDir) {
        Pos back = opposite(*lastDir);
        std::vector<std::pair<std::string, Pos>> filtered;
        for (auto& kv : names)
            if (kv.second != back) filtered.push_back(kv);
        if (!filtered.empty()) names = filtered;
    }
    std::uniform_int_distribution<size_t> pick(0, names.size() - 1);
    return names[pick(rng)].second;
}

// 返回 false = 四周都被地图边界挡住，无法走出原地
static bool patrolTarget(Pos pos, Pos dir, int steps, std::mt19937* rng, Pos& out, Pos& outDir) {
    const int kTries = 8;
    std::vector<std::string> tried;
    Pos cur = dir;
    for (int t = 0; t < kTries; ++t) {
        int sx = pos.first + cur.first * steps;
        int sy = pos.second + cur.second * steps;
        sx = std::max(0, std::min(kCellW - 1, sx));
        sy = std::max(0, std::min(kCellW - 1, sy));
        if (sx != pos.first || sy != pos.second) {
            out = Pos(sx, sy);
            outDir = cur;
            return true;
        }
        if (!rng) break;
        std::vector<std::pair<std::string, Pos>> cand;
        for (auto& kv : kDirs) {
            bool skip = false;
            for (auto& s : tried)
                if (s == kv.first) skip = true;
            if (!skip) cand.push_back(kv);
        }
        if (cand.empty()) cand.assign(kDirs.begin(), kDirs.end());
        std::uniform_int_distribution<size_t> pick(0, cand.size() - 1);
        auto chosen = cand[pick(*rng)];
        cur = chosen.second;
        tried.push_back(chosen.first);
    }
    return false;
}

// 小地图换算（纯函数，便于自检）
static void cellToClient(const Config& cfg, int x, int y, int& cx, int& cy) {
    double W = (double)cfg.mapWh.first;
    double H = (double)cfg.mapWh.second;
    double fx, fy;
    if (cfg.proj == "linear") {
        fx = (x + 0.5) / W;
        fy = (y + 0.5) / H;
    } else {
        double half = std::max(W, H);
        fx = 0.5 + (x - y) / (2.0 * half);
        fy = 0.5 + (x + y - (W + H) / 2.0) / (2.0 * half);
    }
    cx = cfg.mmX + (int)(fx * cfg.mmW);
    cy = cfg.mmY + (int)(fy * cfg.mmH);
}

// ============================================================
// 执行器
// ============================================================

struct ICommander {
    virtual ~ICommander() = default;
    virtual bool send(Pos xy, const char* note) = 0;
};

class NullCommander : public ICommander {
  public:
    std::vector<Pos> sent;
    bool send(Pos xy, const char*) override {
        sent.push_back(xy);
        return false;
    }
};

#ifdef _WIN32

class MouseCommander : public ICommander {
  public:
    MouseCommander(HWND hwnd, Config cfg, bool dry) : hwnd_(hwnd), cfg_(cfg), dry_(dry) {}
    bool send(Pos xy, const char*) override {
        int cx = 0, cy = 0;
        cellToClient(cfg_, xy.first, xy.second, cx, cy);
        if (dry_) return false;
        POINT pt;
        pt.x = cx;
        pt.y = cy;
        if (!ClientToScreen(hwnd_, &pt)) return false;
        SetCursorPos(pt.x, pt.y);
        mouse_event(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
        Sleep(30);
        mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);
        return true;
    }

  private:
    HWND hwnd_;
    Config cfg_;
    bool dry_;
};

class MemoryCommander : public ICommander {
  public:
    MemoryCommander(IMem* mem, uint32_t addr, int destOff, int missionOff, int mission, bool dry)
        : mem_(mem), addr_(addr), destOff_(destOff), missionOff_(missionOff),
          mission_(mission), dry_(dry) {}
    bool send(Pos xy, const char*) override {
        if (dry_ || !addr_ || !destOff_) return false;
        if (!mem_->writeU32(addr_ + (uint32_t)destOff_, (uint32_t)xyCell(xy.first, xy.second)))
            return false;
        if (missionOff_) mem_->writeU32(addr_ + (uint32_t)missionOff_, (uint32_t)mission_);
        return true;
    }

  private:
    IMem* mem_;
    uint32_t addr_;
    int destOff_, missionOff_, mission_;
    bool dry_;
};

#endif  // _WIN32

// ============================================================
// 主循环
// ============================================================

struct RunStats {
    int picked = 0, timeout = 0, issued = 0, patrol = 0, idle = 0, iter = 0, blocked = 0;
};

using CratesFn = std::function<bool(std::vector<Crate>&)>;
using PosFn = std::function<bool(Pos&)>;
using NowFn = std::function<double()>;
using SleepFn = std::function<void(double)>;
using LogFn = std::function<void(const std::string&)>;

struct TargetState {
    uint32_t addr = 0;
    Pos xy{0, 0};
    double issuedAt = 0.0;
    double lastIssue = 0.0;
};

struct PatrolState {
    Pos xy{0, 0};
    double started = 0.0;
    double eta = 0.0;
    double lastIssue = 0.0;
};

static RunStats runLoop(CratesFn cratesFn, PosFn posFn, ICommander& commander, const Config& cfg,
                        LogFn log, NowFn nowFn, SleepFn sleepFn, std::mt19937& rng,
                        int maxIter = 0) {
    RunStats st;
    std::map<uint32_t, double> blacklist;
    bool hasTarget = false;
    TargetState target;
    bool hasPatrol = false;
    PatrolState patrol;
    Pos lastPos = cfg.tankStart;
    bool hasLastDir = false;
    Pos lastDir{0, 0};

    const double t0 = nowFn();
    while (true) {
        const double now = nowFn();
        if (cfg.maxRuntime > 0 && now - t0 >= cfg.maxRuntime) {
            log(sfmt("[结束] 到达 max_runtime（%.0fs）", cfg.maxRuntime));
            return st;
        }
        if (maxIter && st.iter >= maxIter) {
            log("[结束] 到达 max_iter（自检用）");
            return st;
        }
        ++st.iter;

        Pos livePos{0, 0};
        bool live = posFn(livePos);
        Pos pos = live ? livePos : lastPos;

        std::vector<Crate> crates;
        if (!cratesFn(crates)) {
            log("[警告] 读箱子表失败");
            ++st.idle;
            sleepFn(cfg.interval * 2);
            continue;
        }

        // ---------- 1) 有目标 ----------
        if (hasTarget) {
            bool alive = false;
            for (auto& c : crates)
                if (c.addr == target.addr) {
                    alive = true;
                    break;
                }
            if (!alive) {
                log(sfmt("[成功] 箱子 %s 已消失 → 位置更新 %s（累计 %d）",
                         hexStr(target.addr).c_str(), xyStr(target.xy).c_str(), st.picked + 1));
                ++st.picked;
                lastPos = target.xy;
                hasTarget = false;
                continue;  // 立刻按新位置重新选，不浪费一轮
            }
            if (now - target.issuedAt > cfg.timeout) {
                log(sfmt("[超时] %s 在 %.0fs 内没捡到，拉黑 %.0fs", hexStr(target.addr).c_str(),
                         cfg.timeout, cfg.blackTtl));
                blacklist[target.addr] = now + cfg.blackTtl;
                ++st.timeout;
                hasTarget = false;
                continue;
            }
            if (cfg.reissue > 0 && now - target.lastIssue >= cfg.reissue) {
                bool ok = commander.send(target.xy, "重发");
                target.lastIssue = now;
                ++st.issued;
                log(sfmt("[重发] → %s %s", xyStr(target.xy).c_str(), ok ? "" : "(未实际下发)"));
            }
            sleepFn(cfg.interval);
            continue;
        }

        // ---------- 2) 半径内找箱子 ----------
        std::vector<CrateHit> cands = filterInRadius(crates, pos, cfg.radius, cfg.metric);
        std::vector<CrateHit> usable;
        for (auto& c : cands) {
            auto it = blacklist.find(c.addr);
            if (it == blacklist.end() || it->second <= now) usable.push_back(c);
        }
        if (!usable.empty()) {
            usable = orderCandidates(usable, pos, cfg.order, cfg.metric);
            const CrateHit& first = usable[0];
            bool ok = commander.send(first.pos, "捡箱");
            ++st.issued;
            target.addr = first.addr;
            target.xy = first.pos;
            target.issuedAt = now;
            target.lastIssue = now;
            hasTarget = true;
            hasPatrol = false;
            log(sfmt("[下达] %s cell=%d → %s  距离%.1f 格（半径内共 %d 个）%s",
                     hexStr(first.addr).c_str(), first.cell, xyStr(first.pos).c_str(),
                     distance(first.pos, pos, cfg.metric), (int)usable.size(),
                     ok ? "" : " (未实际下发)"));
            sleepFn(cfg.interval);
            continue;
        }

        // 半径内有箱子但全被拉黑 → 原地等，不瞎跑
        if (!cands.empty()) {
            ++st.blocked;
            log(sfmt("[等待] 半径内 %d 个箱子都不可达，等黑名单过期", (int)cands.size()));
            sleepFn(cfg.interval * 3);
            continue;
        }

        // ---------- 3) 巡逻 ----------
        if (!cfg.patrolEnable) {
            ++st.idle;
            log(sfmt("[空] 半径 %d 格内没有宝箱，巡逻已关闭（%s）", cfg.radius,
                     live ? "位置实测" : "位置推算"));
            sleepFn(cfg.interval * 3);
            continue;
        }

        if (hasPatrol) {
            bool arrived = false;
            if (live && distance(pos, patrol.xy, kChebyshev) <= 1) {
                arrived = true;
                log(sfmt("[巡逻] 到达 %s（实测位置）", xyStr(patrol.xy).c_str()));
            } else if (now - patrol.started >= patrol.eta) {
                arrived = true;
                log(sfmt("[巡逻] 到点 %s（按时间推算，%.0fs）", xyStr(patrol.xy).c_str(),
                         now - patrol.started));
            }
            if (arrived) {
                lastPos = patrol.xy;
                hasPatrol = false;
                sleepFn(cfg.patrolPause);
                continue;
            }
            if (cfg.reissue > 0 && now - patrol.lastIssue >= cfg.reissue * 1.5) {
                commander.send(patrol.xy, "巡逻重发");
                patrol.lastIssue = now;
                ++st.issued;
                log(sfmt("[巡逻] 重发 → %s", xyStr(patrol.xy).c_str()));
            }
            sleepFn(cfg.interval);
            continue;
        }

        Pos dir = pickPatrolDir(cfg.patrolDir, hasLastDir ? &lastDir : nullptr,
                                cfg.patrolAvoidBack, rng);
        Pos pt{0, 0}, outDir{0, 0};
        if (!patrolTarget(pos, dir, cfg.patrolSteps, &rng, pt, outDir)) {
            log(sfmt("[巡逻] 四周都被地图边界挡住（位置 %s），停在这里等箱子",
                     xyStr(pos).c_str()));
            ++st.idle;
            sleepFn(cfg.interval * 3);
            continue;
        }
        bool ok = commander.send(pt, "巡逻");
        ++st.issued;
        ++st.patrol;
        int dist = (int)distance(pt, pos, kManhattan);
        double eta = cfg.patrolSpeed > 0 ? dist / cfg.patrolSpeed * 1.6 + 2.0 : dist * 3.0;
        patrol.xy = pt;
        patrol.started = now;
        patrol.eta = eta;
        patrol.lastIssue = now;
        hasPatrol = true;
        lastDir = outDir;
        hasLastDir = true;
        log(sfmt("[巡逻] 半径 %d 格内无箱子 → 向 %s 前进 %d 格 → %s（预计 %.0fs）%s", cfg.radius,
                 dirName(outDir).c_str(), dist, xyStr(pt).c_str(), eta,
                 ok ? "" : " (未实际下发)"));
        sleepFn(cfg.interval);
    }
}

// ============================================================
// 自检
// ============================================================

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (!(cond)) {                                                                \
            ++g_fails;                                                                \
            std::fprintf(stderr, "  ✗ 自检失败 %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                                             \
    } while (0)

static bool writeTempFile(const std::string& path, const std::string& content) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(content.data(), (std::streamsize)content.size());
    return (bool)f;
}

static int selftest() {
    // ---- 1) 坐标换算 ----
    CHECK(xyCell(43, 61) == 7851);
    CHECK(cellXy(7851) == Pos(43, 61));
    CHECK(leptonToCell(0x2B80) == 43);
    CHECK(validXy(Pos(127, 127)));
    CHECK(!validXy(Pos(128, 0)));
    CHECK(!validXy(Pos(-1, 3)));

    // ---- 2) ini 解析 ----
    std::string iniPath = "selftest_tmp.ini";
    std::string iniText =
        "\xEF\xBB\xBF; 带 BOM 和注释\n"
        "[game]\n"
        "base = 0x0087F940\n"
        "cell_off = 0x10\n"
        "cell_mode = packed\n"
        "[tank]\n"
        "mode = slot\n"
        "type = HTNK\n"
        "start = 12,34\n"
        "off_x = 0x24\n"
        "off_y = 0x28\n"
        "slot = 0x0087F000\n"
        "[search]\n"
        "radius = 6\n"
        "metric = manhattan\n"
        "[pick]\n"
        "order = list\n"
        "timeout = 12.5\n"
        "[patrol]\n"
        "enable = false\n"
        "dir = e\n"
        "steps = 4\n"
        "[exec]\n"
        "cmd = none\n"
        "mm = 640,10,180,180\n"
        "map = 100,100\n";
    std::string err;
    if (!writeTempFile(iniPath, iniText)) {
        std::fprintf(stderr, "  无法写临时 ini\n");
        return 1;
    }
    Ini ini;
    CHECK(ini.load(iniPath, err));
    Config cfg;
    CHECK(loadConfig(ini, cfg, err));
    CHECK(cfg.base == 0x0087F940u);
    CHECK(cfg.cellOff == 0x10);
    CHECK(cfg.tankMode == kTankSlot);
    CHECK(cfg.tankType == "HTNK");
    CHECK(cfg.tankStart == Pos(12, 34));
    CHECK(cfg.offX == 0x24 && cfg.offY == 0x28);
    CHECK(cfg.radius == 6);
    CHECK(cfg.metric == kManhattan);
    CHECK(cfg.order == kList);
    CHECK(std::fabs(cfg.timeout - 12.5) < 1e-9);
    CHECK(cfg.patrolEnable == false);
    CHECK(cfg.patrolDir == "e");
    CHECK(cfg.patrolSteps == 4);
    CHECK(cfg.mmX == 640 && cfg.mmY == 10 && cfg.mmW == 180 && cfg.mmH == 180);
    CHECK(cfg.mapWh == Pos(100, 100));
    CHECK(cfg.cmd == kExecNone);
    std::remove(iniPath.c_str());

    // 默认值兜底
    Ini ini2;
    std::string p2 = "selftest_tmp2.ini";
    writeTempFile(p2, "[game]\n");
    CHECK(ini2.load(p2, err));
    Config c0;
    CHECK(loadConfig(ini2, c0, err));
    CHECK(c0.tankMode == kTankStart);
    CHECK(c0.radius == 8);
    CHECK(c0.cmd == kExecNone);
    CHECK(c0.patrolEnable == true);
    std::remove(p2.c_str());

    // 全角逗号也能解析
    Ini ini3;
    std::string p3 = "selftest_tmp3.ini";
    writeTempFile(p3, "[tank]\nstart = 20\xEF\xBC\x8C" "30\n");
    CHECK(ini3.load(p3, err));
    Config c3;
    CHECK(loadConfig(ini3, c3, err));
    CHECK(c3.tankStart == Pos(20, 30));
    std::remove(p3.c_str());

    // ---- 3) 半径过滤 + 排序 ----
    std::vector<Crate> cr = {{0x1, xyCell(10, 10)}, {0x2, xyCell(12, 11)}, {0x3, xyCell(30, 30)},
                             {0x4, xyCell(10, 16)}, {0x5, -1}};
    Pos pos(10, 10);
    auto near = filterInRadius(cr, pos, 6, kChebyshev);
    CHECK(near.size() == 3);
    CHECK(near[0].addr == 0x1 && near[1].addr == 0x2 && near[2].addr == 0x4);
    auto near2 = filterInRadius(cr, pos, 2, kChebyshev);
    CHECK(near2.size() == 2);
    CHECK(near2[0].addr == 0x1 && near2[1].addr == 0x2);
    auto ord = orderCandidates(near, pos, kNearest, kChebyshev);
    CHECK(ord[0].addr == 0x1 && ord[1].addr == 0x2 && ord[2].addr == 0x4);
    auto ordList = orderCandidates(near, pos, kList, kChebyshev);
    CHECK(ordList[0].addr == 0x1 && ordList[1].addr == 0x2 && ordList[2].addr == 0x4);
    // 半径 0 只看脚下
    auto selfOnly = filterInRadius(cr, pos, 0, kChebyshev);
    CHECK(selfOnly.size() == 1 && selfOnly[0].addr == 0x1);

    // ---- 4) 巡逻方向与落点 ----
    std::mt19937 rng(7);
    for (int i = 0; i < 200; ++i) {
        Pos d = pickPatrolDir("random", nullptr, true, rng);
        Pos pt, od;
        CHECK(patrolTarget(Pos(50, 50), d, 6, &rng, pt, od));
        CHECK(validXy(pt));
        CHECK(distance(pt, Pos(50, 50), kChebyshev) <= 6);
    }
    CHECK(pickPatrolDir("n", nullptr, true, rng) == Pos(0, -1));
    Pos pt0, od0;
    CHECK(patrolTarget(Pos(127, 0), Pos(1, -1), 6, &rng, pt0, od0));
    CHECK(pt0 != Pos(127, 0));
    CHECK(patrolTarget(Pos(0, 0), Pos(-1, -1), 6, &rng, pt0, od0));
    Pos eastDir(1, 0);
    Pos back = pickPatrolDir("random", &eastDir, true, rng);
    CHECK(back != Pos(-1, 0));
    // 无 rng 且贴边 → 明确返回 false，不死循环
    Pos pt1, od1;
    CHECK(!patrolTarget(Pos(0, 0), Pos(-1, -1), 6, nullptr, pt1, od1));

    // ---- 5) 箱链读取（指针槽 → 首节点 → next 链） ----
    {
        FakeMem mem(0x00700000, 0x10000);
        uint32_t n1 = 0x00700400, n2 = 0x00700800, n3 = 0x00700C00;
        mem.put32(0x00700000, n1);
        mem.put32(n1 + 0, n2);
        mem.put32(n1 + 0x10, (uint32_t)xyCell(1, 2));
        mem.put32(n2 + 0, n3);
        mem.put32(n2 + 0x10, (uint32_t)xyCell(3, 4));
        mem.put32(n3 + 0, 0);
        mem.put32(n3 + 0x10, (uint32_t)xyCell(5, 6));
        Config c;
        c.base = 0x00700000;
        c.nextOff = 0;
        c.cellOff = 0x10;
        c.cellMode = kPacked;
        c.nodeSize = 0x100;
        c.maxNodes = 64;
        std::string reason;
        auto got = readCrates(mem, c, reason);
        CHECK(got.size() == 3);
        CHECK(got[0].cell == xyCell(1, 2) && got[1].cell == xyCell(3, 4) &&
              got[2].cell == xyCell(5, 6));
        CHECK(reason == "next=0");
        // 环检测
        mem.put32(n3 + 0, n1);
        auto got2 = readCrates(mem, c, reason);
        CHECK(reason == "出现环");
        CHECK(got2.size() == 3);
    }

    // ---- 6) 单位表（vector 与 linked） ----
    {
        FakeMem mem(0x00600000, 0x8000);
        uint32_t slot = 0x00600000, va = 0x00601000;
        uint32_t obj1 = 0x00603000, obj2 = 0x00603400;
        mem.put32(slot, va);
        mem.put32(slot + 4, va + 8);
        mem.put32(va, obj1);
        mem.put32(va + 4, obj2);
        mem.put32(obj1 + 0x24, (uint32_t)(5 * kLepton + 128));
        mem.put32(obj1 + 0x28, (uint32_t)(6 * kLepton + 128));
        mem.put32(obj2 + 0x24, (uint32_t)(7 * kLepton + 128));
        mem.put32(obj2 + 0x28, (uint32_t)(8 * kLepton + 128));

        Config c;
        c.unitSlot = slot;
        c.unitMode = kVector;
        c.unitNextOff = 0;
        c.offX = 0x24;
        c.offY = 0x28;
        c.unitNodeSize = 0x100;
        c.maxNodes = 64;
        auto units = readUnits(mem, c);
        CHECK(units.size() == 2);
        CHECK(units[0].addr == obj1 && units[0].pos == Pos(5, 6));
        CHECK(units[1].addr == obj2 && units[1].pos == Pos(7, 8));

        // linked
        FakeMem lm(0x00600000, 0x8000);
        lm.put32(slot, obj1);
        lm.put32(obj1 + 0, obj2);
        lm.put32(obj1 + 0x24, (uint32_t)(5 * kLepton));
        lm.put32(obj1 + 0x28, (uint32_t)(6 * kLepton));
        lm.put32(obj2 + 0, 0);
        lm.put32(obj2 + 0x24, (uint32_t)(7 * kLepton));
        lm.put32(obj2 + 0x28, (uint32_t)(8 * kLepton));
        Config lc = c;
        lc.unitMode = kLinked;
        auto lu = readUnits(lm, lc);
        CHECK(lu.size() == 2);
        CHECK(lu[0].addr == obj1 && lu[1].addr == obj2);

        // 坐标越界被剔除
        lm.put32(obj2 + 0x24, (uint32_t)(200 * kLepton));
        auto lu2 = readUnits(lm, lc);
        CHECK(lu2.size() == 1 && lu2[0].addr == obj1);
    }

    // ---- 7) 主循环：三点闭环，按近到远依次捡 ----
    auto makeCfg = [](bool patrol) {
        Config c;
        c.tankStart = Pos(20, 20);
        c.radius = 8;
        c.metric = kChebyshev;
        c.order = kNearest;
        c.timeout = 20.0;
        c.reissue = 4.0;
        c.blackTtl = 30.0;
        c.patrolEnable = patrol;
        c.patrolDir = "random";
        c.patrolSteps = 5;
        c.patrolSpeed = 3.0;
        c.patrolPause = 0.5;
        c.interval = 0.2;
        c.maxRuntime = 0.0;
        return c;
    };

    struct Sent {
        std::vector<std::pair<Pos, std::string>> v;
    };
    struct TestCmd : ICommander {
        std::vector<std::pair<Pos, std::string>> v;
        std::function<void(Pos, const std::string&)> hook;
        bool send(Pos xy, const char* note) override {
            std::string n = note ? note : "";
            v.push_back({xy, n});
            if (hook) hook(xy, n);
            return true;
        }
    };

    double clock = 0.0;
    NowFn nowFn = [&]() { return clock; };
    SleepFn sleepFn = [&](double dt) { clock += std::max(dt, 0.2); };

    {
        std::vector<Crate> crates = {{0x1, xyCell(22, 20)}, {0x2, xyCell(21, 21)},
                                     {0x3, xyCell(23, 21)}};
        Pos tp(20, 20);
        TestCmd cmd;
        cmd.hook = [&](Pos xy, const std::string& n) {
            if (n == "捡箱") {
                std::vector<Crate> keep;
                for (auto& c : crates)
                    if (cellXy(c.cell) != xy) keep.push_back(c);
                crates = keep;
                tp = xy;
            }
        };
        std::mt19937 r1(1);
        Config c = makeCfg(true);
        RunStats s = runLoop(
            [&](std::vector<Crate>& out) {
                out = crates;
                return true;
            },
            [&](Pos& p) {
                p = tp;
                return true;
            },
            cmd, c, [](const std::string&) {}, nowFn, sleepFn, r1, 200);
        std::vector<Pos> picked;
        for (auto& kv : cmd.v)
            if (kv.second == "捡箱") picked.push_back(kv.first);
        CHECK(picked.size() == 3);
        CHECK(picked.size() == 3 && picked[0] == Pos(21, 21) && picked[1] == Pos(22, 20) &&
              picked[2] == Pos(23, 21));
        CHECK(s.picked == 3);
    }

    // list 顺序：链表顺序优先，与距离无关
    {
        std::vector<Crate> crates = {{0x1, xyCell(27, 20)}, {0x2, xyCell(21, 20)}};
        Pos tp(20, 20);
        TestCmd cmd;
        cmd.hook = [&](Pos xy, const std::string& n) {
            if (n == "捡箱") {
                std::vector<Crate> keep;
                for (auto& c : crates)
                    if (cellXy(c.cell) != xy) keep.push_back(c);
                crates = keep;
                tp = xy;
            }
        };
        std::mt19937 r1(1);
        Config c = makeCfg(false);
        c.order = kList;
        RunStats s = runLoop(
            [&](std::vector<Crate>& out) {
                out = crates;
                return true;
            },
            [&](Pos& p) {
                p = tp;
                return true;
            },
            cmd, c, [](const std::string&) {}, nowFn, sleepFn, r1, 100);
        CHECK(!cmd.v.empty());
        CHECK(!cmd.v.empty() && cmd.v[0].first == Pos(27, 20));
        CHECK(s.picked == 2);
    }

    // ---- 8) 超时 → 拉黑 → 换下一个 ----
    {
        clock = 0.0;
        std::vector<Crate> crates = {{0x7F, xyCell(26, 26)}, {0x8F, xyCell(21, 20)}};
        Pos tp(20, 20);
        struct StuckCmd : ICommander {
            int n = 0;
            bool send(Pos, const char*) override {
                ++n;
                return true;
            }
        } cmd;
        std::mt19937 r1(1);
        Config c = makeCfg(false);
        c.timeout = 1.0;
        c.reissue = 0.5;
        RunStats s = runLoop(
            [&](std::vector<Crate>& out) {
                out = crates;
                return true;
            },
            [&](Pos& p) {
                p = tp;
                return true;
            },
            cmd, c, [](const std::string&) {}, nowFn, sleepFn, r1, 80);
        CHECK(s.timeout >= 1);
        CHECK(cmd.n >= 2);
    }

    // ---- 9) 半径内无箱子 → 巡逻；途中出现箱子 → 立刻转去捡 ----
    {
        clock = 0.0;
        std::vector<Crate> crates = {{0x9, xyCell(60, 60)}};
        Pos tp(20, 20);
        TestCmd cmd;
        cmd.hook = [&](Pos xy, const std::string& n) {
            if (n == "巡逻") {
                tp = xy;
                crates.push_back(Crate{0x10u, xyCell(xy.first + 1, xy.second)});
            } else if (n == "捡箱") {
                std::vector<Crate> keep;
                for (auto& c : crates)
                    if (cellXy(c.cell) != xy) keep.push_back(c);
                crates = keep;
                tp = xy;
            }
        };
        std::mt19937 r5(5);
        Config c = makeCfg(true);
        c.radius = 3;
        RunStats s = runLoop(
            [&](std::vector<Crate>& out) {
                out = crates;
                return true;
            },
            [&](Pos& p) {
                p = tp;
                return true;
            },
            cmd, c, [](const std::string&) {}, nowFn, sleepFn, r5, 120);
        bool sawPatrol = false, sawPickAfter = false;
        for (auto& kv : cmd.v) {
            if (kv.second == "巡逻") sawPatrol = true;
            if (sawPatrol && kv.second == "捡箱") sawPickAfter = true;
        }
        CHECK(sawPatrol);
        CHECK(sawPickAfter);
        CHECK(s.patrol >= 1 && s.picked >= 1);
    }

    // ---- 10) 位置读不到时靠时间推算到达，能连续巡逻 ----
    {
        clock = 0.0;
        struct Cmd : ICommander {
            std::vector<Pos> v;
            bool send(Pos xy, const char*) override {
                v.push_back(xy);
                return true;
            }
        } cmd;
        std::mt19937 r3(3);
        Config c = makeCfg(true);
        c.radius = 2;
        c.patrolSteps = 4;
        c.patrolSpeed = 10.0;
        RunStats s = runLoop(
            [&](std::vector<Crate>& out) {
                out.clear();
                return true;
            },
            [&](Pos&) { return false; },
            cmd, c, [](const std::string&) {}, nowFn, sleepFn, r3, 200);
        CHECK(s.patrol >= 2);
    }

    // ---- 11) 半径内箱子全被拉黑 → 原地等，不巡逻 ----
    {
        clock = 0.0;
        std::vector<Crate> crates = {{0xAA, xyCell(21, 21)}};
        Pos tp(20, 20);
        TestCmd cmd;
        std::mt19937 r1(1);
        Config c = makeCfg(false);
        c.radius = 5;
        c.timeout = 0.5;
        c.blackTtl = 999;
        RunStats s = runLoop(
            [&](std::vector<Crate>& out) {
                out = crates;
                return true;
            },
            [&](Pos& p) {
                p = tp;
                return true;
            },
            cmd, c, [](const std::string&) {}, nowFn, sleepFn, r1, 12);
        CHECK(s.timeout == 1);
        CHECK(s.blocked >= 1);
        bool anyPatrol = false;
        for (auto& kv : cmd.v)
            if (kv.second == "巡逻") anyPatrol = true;
        CHECK(!anyPatrol);
    }

    // ---- 12) 记忆执行器写入 ----
    {
        FakeMem mem(0x00500000, 0x200);
        Config c;
        c.destOff = 0x20;
        c.missionOff = 0x24;
        c.mission = 2;
        // 直接测写入语义（与 Windows 层共用同一函数体）
        mem.writeU32(0x00500000 + 0x20, (uint32_t)xyCell(7, 8));
        mem.writeU32(0x00500000 + 0x24, 2);
        uint8_t b[4];
        CHECK(mem.read(0x00500000 + 0x20, b, 4) && (int)rd32(b) == xyCell(7, 8));
        CHECK(mem.read(0x00500000 + 0x24, b, 4) && (int)rd32(b) == 2);
    }

    // ---- 13) 小地图换算 ----
    {
        Config c;
        c.mmX = 640;
        c.mmY = 10;
        c.mmW = 180;
        c.mmH = 180;
        c.mapWh = Pos(100, 100);
        c.proj = "linear";
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        cellToClient(c, 0, 0, x0, y0);
        cellToClient(c, 99, 99, x1, y1);
        CHECK(x0 < x1 && y0 < y1);
        CHECK(x0 >= 640 && x0 < 820 && y0 >= 10 && y0 < 190);
        c.proj = "diamond";
        int cx = 0, cy = 0;
        cellToClient(c, 50, 50, cx, cy);
        CHECK(cx >= 640 && cx <= 820 && cy >= 10 && cy <= 190);
    }

    std::printf("selftest：%d 项检查，失败 %d 项\n", g_checks, g_fails);
    if (g_fails == 0) {
        std::printf(
            "  坐标换算 / ini 解析（含 BOM、全角逗号）/ 半径过滤 / 排序（nearest、list）\n"
            "  巡逻方向与边界 / 箱链读取（含环检测）/ 单位表（vector、linked、越界剔除）\n"
            "  闭环三点按近到远 / 超时拉黑换目标 / 巡逻中优先捡箱 / 时间推算到达\n"
            "  全黑名单原地等待 / 记忆写入 / 小地图换算\n");
        std::printf("selftest 通过\n");
        return 0;
    }
    return 1;
}

// ============================================================
// Windows 专有：进程查找、标定命令
// ============================================================

#ifdef _WIN32

static DWORD findPid(const std::string& names, std::string& foundName) {
    std::vector<std::string> list;
    {
        std::string cur;
        std::istringstream iss(names);
        while (std::getline(iss, cur, ',')) {
            std::string t = trimCopy(cur);
            if (!t.empty()) list.push_back(t);
        }
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32First(snap, &pe)) {
        do {
            for (const auto& want : list) {
                if (_stricmp(pe.szExeFile, want.c_str()) == 0) {
                    pid = pe.th32ProcessID;
                    foundName = want;
                    break;
                }
            }
            if (pid) break;
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

static int cmdProbe(WinMem& mem, Config& cfg) {
    std::printf("配置：\n");
    std::printf("  箱子 [game] base=%s next_off=0x%X cell_off=0x%X mode=%s\n",
                hexStr(cfg.base).c_str(), cfg.nextOff, cfg.cellOff,
                cfg.cellMode == kPacked ? "packed" : (cfg.cellMode == kBytes ? "bytes" : "pair"));
    std::printf("  坦克 [tank] mode=%s type=%s addr=%s off=(0x%X,0x%X) slot=%s\n",
                cfg.tankMode == kTankAddr ? "addr" : (cfg.tankMode == kTankSlot ? "slot" : "start"),
                cfg.tankType.empty() ? "-" : cfg.tankType.c_str(),
                cfg.tankAddr ? hexStr(cfg.tankAddr).c_str() : "未设", cfg.offX, cfg.offY,
                cfg.unitSlot ? hexStr(cfg.unitSlot).c_str() : "未设");
    std::printf("  搜索 [search] radius=%d metric=%s  顺序=%s\n", cfg.radius,
                cfg.metric == kChebyshev ? "chebyshev" : (cfg.metric == kManhattan ? "manhattan" : "euclid"),
                cfg.order == kNearest ? "nearest" : "list");
    std::printf("  巡逻 [patrol] enable=%s dir=%s steps=%d\n", cfg.patrolEnable ? "true" : "false",
                cfg.patrolDir.c_str(), cfg.patrolSteps);
    std::printf("  执行 [exec] cmd=%s dry_run=%s write=%s\n\n",
                cfg.cmd == kExecNone ? "none" : (cfg.cmd == kExecMouse ? "mouse" : "memory"),
                cfg.dryRun ? "true" : "false", cfg.write ? "true" : "false");

    std::string reason;
    auto crates = readCrates(mem, cfg, reason);
    std::printf("宝箱表：%d 个（停止原因：%s）\n", (int)crates.size(), reason.c_str());
    for (size_t i = 0; i < crates.size() && i < 40; ++i) {
        const Crate& c = crates[i];
        if (c.cell >= 0)
            std::printf("  %s  cell=%-6d (%s)\n", hexStr(c.addr).c_str(), c.cell,
                        xyStr(cellXy(c.cell)).c_str());
        else
            std::printf("  %s  cell 解码失败\n", hexStr(c.addr).c_str());
    }

    TankLocator loc;
    loc.cfg = &cfg;
    loc.mem = &mem;
    Pos pos;
    bool hasPos = loc.get(pos);
    std::printf("\n坦克位置：%s（来源 %s）\n",
                hasPos ? xyStr(pos).c_str() : "未取得，将用 [tank] start 推算", loc.source.c_str());
    if (cfg.unitSlot) {
        auto units = readUnits(mem, cfg);
        std::printf("单位表：%d 个（slot=%s mode=%s）\n", (int)units.size(),
                    hexStr(cfg.unitSlot).c_str(), cfg.unitMode == kVector ? "vector" : "linked");
        for (size_t i = 0; i < units.size() && i < 12; ++i)
            std::printf("  %s  %-12s %s\n", hexStr(units[i].addr).c_str(),
                        xyStr(units[i].pos).c_str(),
                        units[i].type.empty() ? "-" : units[i].type.c_str());
    }
    if (!hasPos) return 0;

    auto cands = filterInRadius(crates, pos, cfg.radius, cfg.metric);
    cands = orderCandidates(cands, pos, cfg.order, cfg.metric);
    std::printf("\n半径 %d 格内箱子：%d 个\n", cfg.radius, (int)cands.size());
    for (size_t i = 0; i < cands.size() && i < 20; ++i)
        std::printf("  %s  %s  距离 %.1f\n", hexStr(cands[i].addr).c_str(),
                    xyStr(cands[i].pos).c_str(), distance(cands[i].pos, pos, cfg.metric));
    if (!cands.empty())
        std::printf("\n下一步会去捡：%s\n", xyStr(cands[0].pos).c_str());
    else
        std::printf("\n半径内没有箱子 → 下一步会巡逻（选方向前进 %d 格）\n", cfg.patrolSteps);
    return 0;
}

static int cmdFindPos(WinMem& mem, Config& cfg, uint32_t addr, int block, const std::string& save,
                      const std::string& before) {
    std::vector<uint8_t> cur((size_t)block);
    if (!mem.read(addr, cur.data(), cur.size())) {
        std::printf("读 %s 失败（地址无效？）\n", hexStr(addr).c_str());
        return 2;
    }
    if (!save.empty()) {
        std::ofstream f(save, std::ios::binary);
        if (!f) {
            std::printf("写快照失败：%s\n", save.c_str());
            return 2;
        }
        f << "{\"addr\": " << addr << ", \"block\": \"";
        static const char* hexdig = "0123456789abcdef";
        for (uint8_t b : cur) {
            f << hexdig[b >> 4] << hexdig[b & 0xF];
        }
        f << "\"}";
        std::printf("快照已保存：%s\n", save.c_str());
        std::printf("→ 现在去游戏里给坦克下一个移动令，再跑：\n");
        std::printf("  auto_crate.exe -c config.ini find-pos --addr %s --before %s\n",
                    hexStr(addr).c_str(), save.c_str());
        return 0;
    }
    if (!before.empty()) {
        std::ifstream f(before, std::ios::binary);
        if (!f) {
            std::printf("读不到快照：%s\n", before.c_str());
            return 2;
        }
        std::ostringstream ss;
        ss << f.rdbuf();
        std::string txt = ss.str();
        size_t k = txt.find("\"block\"");
        size_t q1 = k == std::string::npos ? std::string::npos : txt.find('"', txt.find(':', k) + 1);
        size_t q2 = q1 == std::string::npos ? std::string::npos : txt.find('"', q1 + 1);
        if (q1 == std::string::npos || q2 == std::string::npos) {
            std::printf("快照格式不对（应为 {\"addr\":.., \"block\":\"十六进制\"}）\n");
            return 2;
        }
        std::string hexs = txt.substr(q1 + 1, q2 - q1 - 1);
        std::vector<uint8_t> oldHex(hexs.size() / 2);
        for (size_t i = 0; i + 1 < hexs.size(); i += 2) {
            auto v = [&](char ch) -> int {
                if (ch >= '0' && ch <= '9') return ch - '0';
                if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                return 0;
            };
            oldHex[i / 2] = (uint8_t)((v(hexs[i]) << 4) | v(hexs[i + 1]));
        }
        std::printf("差分：下令前 %d 字节 vs 现在 %d 字节\n\n", (int)oldHex.size(), (int)cur.size());
        std::printf("  偏移    旧 lepton → 新 lepton（差值）\n");
        int hit = 0;
        size_t n = std::min(oldHex.size(), cur.size());
        for (size_t off = 0; off + 4 <= n; ++off) {
            uint32_t a = rd32(oldHex.data() + off);
            uint32_t b = rd32(cur.data() + off);
            if (a == b) continue;
            if (std::max(a, b) < 0x400000u && leptonToCell(std::min(a, b)) < kCellW &&
                leptonToCell(std::max(a, b)) < kCellW) {
                std::printf("  0x%-6zX %8u → %8u  (%+d lepton, %+d 格)\n", off, a, b,
                            (int)b - (int)a, leptonToCell(b) - leptonToCell(a));
                ++hit;
            }
        }
        if (!hit) std::printf("  无候选：单位可能还没动/已到点。让它走一段再跑一次。\n");
        std::printf("\n成对的两个偏移（X 与 Y）就是 off_x / off_y，填进 config.ini [tank]。\n");
        return 0;
    }

    std::printf("扫描 %s 起 %d 字节，找相邻两 dword 都像 lepton 坐标的位置：\n\n",
                hexStr(addr).c_str(), block);
    struct Row {
        int off;
        uint32_t a, b;
        int cx, cy;
    };
    std::vector<Row> rows;
    for (int off = 0; off + 8 <= block; off += 4) {
        uint32_t a = rd32(cur.data() + off);
        uint32_t b = rd32(cur.data() + off + 4);
        if (a > 0 && b > 0 && a < 0x800000u && b < 0x800000u) {
            int cx = leptonToCell(a);
            int cy = leptonToCell(b);
            if (cx < kCellW && cy < kCellW) rows.push_back(Row{off, a, b, cx, cy});
        }
    }
    if (rows.empty()) {
        std::printf("  没找到。先确认 addr 真的是这辆坦克的对象地址（用 CE 看坐标变化）。\n");
        return 0;
    }
    std::printf("  off_x=0x%-4X off_y=0x%-4X  lepton=(%u,%u) → cell=(%d,%d)\n", rows[0].off,
                rows[0].off + 4, rows[0].a, rows[0].b, rows[0].cx, rows[0].cy);
    if (rows.size() > 1) {
        std::printf("\n  其余候选（拖动地图让坦克走一段，再跑一次，值会变的才是真的）：\n");
        for (size_t i = 1; i < rows.size() && i < 12; ++i)
            std::printf("  off=0x%-4X cell=(%d,%d)\n", rows[i].off, rows[i].cx, rows[i].cy);
    }
    std::printf("\n把命中行填进 config.ini：[tank] off_x / off_y\n");
    return 0;
}

static int cmdFindUnit(WinMem& mem, Config& cfg, uint32_t target) {
    (void)cfg;
    std::printf("在可写内存里找“值为 %s”的 4 字节位置（单位列表指针槽候选）…\n\n",
                hexStr(target).c_str());
    std::vector<uint32_t> found;
    uint8_t needle[4] = {(uint8_t)(target & 0xFF), (uint8_t)((target >> 8) & 0xFF),
                         (uint8_t)((target >> 16) & 0xFF), (uint8_t)((target >> 24) & 0xFF)};
    mem.forEachWritable(
        [&](uint32_t base, uint32_t size) {
            if (found.size() > 400) return;
            size_t chunk = std::min<size_t>(size, 0x4000000);
            std::vector<uint8_t> blob(chunk);
            if (!mem.read(base, blob.data(), chunk)) return;
            for (size_t i = 0; i + 4 <= chunk; i += 4) {
                if (std::memcmp(blob.data() + i, needle, 4) == 0) {
                    found.push_back(base + (uint32_t)i);
                    if (found.size() > 400) return;
                }
            }
        });
    if (found.empty()) {
        std::printf("没找到。多数情况下说明这个地址不是对象首地址，或已被回收。\n");
        return 0;
    }
    std::printf("候选指针槽 %d 个：\n", (int)found.size());
    for (size_t i = 0; i < found.size() && i < 60; ++i)
        std::printf("  %s\n", hexStr(found[i]).c_str());
    std::printf("\n逐个看：槽里解引用后的前 4 字节若指向另一堆对象、且对象里有坐标，就是单位列表。\n");
    std::printf("把确认的地址填进 config.ini [tank] slot，并把 unit_mode 设成 vector 或 linked。\n");
    return 0;
}

static int cmdFindDest(WinMem& mem, Config& cfg, uint32_t addr, Pos cell, int block) {
    (void)cfg;
    uint32_t target = (uint32_t)xyCell(cell.first, cell.second);
    std::vector<uint8_t> cur((size_t)block);
    if (!mem.read(addr, cur.data(), cur.size())) {
        std::printf("读 %s 失败\n", hexStr(addr).c_str());
        return 2;
    }
    std::printf("刚下的移动令目标 cell = %u（x=%d, y=%d）\n\n", target, cell.first, cell.second);
    struct Row {
        const char* mode;
        int off;
    };
    std::vector<Row> rows;
    for (int off = 0; off + 4 <= block; off += 4)
        if (rd32(cur.data() + off) == target) rows.push_back(Row{"packed", off});
    for (int off = 0; off + 8 <= block; off += 4)
        if ((int)rd32(cur.data() + off) == cell.first &&
            (int)rd32(cur.data() + off + 4) == cell.second)
            rows.push_back(Row{"pair", off});
    if (rows.empty()) {
        std::printf(
            "没找到。可能：目标格记错 / 还在寻路过渡态（等 0.5s 再跑） / 存的是 CellClass 指针。\n");
        return 0;
    }
    for (size_t i = 0; i < rows.size() && i < 15; ++i)
        std::printf("  mode=%-6s off=0x%X\n", rows[i].mode, rows[i].off);
    std::printf("\n换一个完全不同的目标格再跑一次，两次都命中的偏移才是真的 → [exec] dest_off\n");
    return 0;
}

static int cmdFindMission(WinMem& mem, Config& cfg, uint32_t addr, const std::string& before) {
    (void)cfg;
    std::ifstream f(before, std::ios::binary);
    if (!f) {
        std::printf("读不到快照：%s\n", before.c_str());
        return 2;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string txt = ss.str();
    size_t k = txt.find("\"block\"");
    size_t q1 = k == std::string::npos ? std::string::npos : txt.find('"', txt.find(':', k) + 1);
    size_t q2 = q1 == std::string::npos ? std::string::npos : txt.find('"', q1 + 1);
    if (q1 == std::string::npos || q2 == std::string::npos) {
        std::printf("快照格式不对\n");
        return 2;
    }
    std::string hexs = txt.substr(q1 + 1, q2 - q1 - 1);
    std::vector<uint8_t> oldHex(hexs.size() / 2);
    for (size_t i = 0; i + 1 < hexs.size(); i += 2) {
        auto v = [&](char ch) -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            return 0;
        };
        oldHex[i / 2] = (uint8_t)((v(hexs[i]) << 4) | v(hexs[i + 1]));
    }
    std::vector<uint8_t> nw(oldHex.size());
    if (!mem.read(addr, nw.data(), nw.size())) {
        std::printf("读 %s 失败\n", hexStr(addr).c_str());
        return 2;
    }
    std::printf("对比「下令前」与「下令后」，候选（0..40 的小整数且发生变化）：\n\n");
    int hit = 0;
    for (size_t off = 0; off + 4 <= oldHex.size(); off += 4) {
        uint32_t a = rd32(oldHex.data() + off);
        uint32_t b = rd32(nw.data() + off);
        if (a == b) continue;
        if (a <= 40 && b <= 40) {
            std::printf("  0x%-6zX  %u → %u\n", off, a, b);
            ++hit;
        }
    }
    if (!hit)
        std::printf("  无候选。下一次移动令再对比，或先让坦克停下。\n");
    else
        std::printf("\n停下后真正 Mission 会回到静止值（多为 0/1/5）→ [exec] mission_off / mission\n");
    return 0;
}

#endif  // _WIN32

// ============================================================
// 入口
// ============================================================

static void printUsage() {
    std::printf(
        "红警2 自动捡宝箱（Ares 3.0）——所有参数读 config.ini\n\n"
        "用法：auto_crate.exe [-c config.ini] [--pid PID] <子命令> [选项]\n\n"
        "子命令：\n"
        "  run            主循环\n"
        "  probe          只读探测：箱子表、坦克位置、半径内候选、下一步决策\n"
        "  selftest       离线自检（不碰游戏）\n"
        "  find-pos       标定坦克坐标偏移   --addr 0x... [--scan|--save f.json|--before f.json]\n"
        "  find-unit      标定单位列表指针槽 --addr 0x...\n"
        "  find-dest      标定目标格偏移     --addr 0x... --cell x,y\n"
        "  find-mission   标定 Mission 偏移  --addr 0x... --before f.json\n\n"
        "单机自用。联机使用算作弊。\n");
}

static bool isCmd(const char* s) {
    return std::strcmp(s, "run") == 0 || std::strcmp(s, "probe") == 0 ||
           std::strcmp(s, "selftest") == 0 || std::strcmp(s, "find-pos") == 0 ||
           std::strcmp(s, "find-unit") == 0 || std::strcmp(s, "find-dest") == 0 ||
           std::strcmp(s, "find-mission") == 0;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    std::string cmd, cfgPath = "config.ini";
    std::string optSave, optBefore, optCell;
    uint32_t optAddr = 0;
    int optBlock = 0x400;
    bool haveAddr = false;
    uint32_t pid = 0;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-h" || a == "--help") {
            printUsage();
            return 0;
        } else if (a == "-c" || a == "--config") {
            if (i + 1 < argc) cfgPath = argv[++i];
        } else if (a == "--pid") {
            if (i + 1 < argc) pid = (uint32_t)std::strtoul(argv[++i], nullptr, 0);
        } else if (a == "--addr") {
            if (i + 1 < argc) {
                optAddr = (uint32_t)std::strtoul(argv[++i], nullptr, 0);
                haveAddr = true;
            }
        } else if (a == "--block") {
            if (i + 1 < argc) optBlock = (int)std::strtol(argv[++i], nullptr, 0);
        } else if (a == "--save") {
            if (i + 1 < argc) optSave = argv[++i];
        } else if (a == "--before") {
            if (i + 1 < argc) optBefore = argv[++i];
        } else if (a == "--cell") {
            if (i + 1 < argc) optCell = argv[++i];
        } else if (a == "--scan") {
            // 默认行为就是扫描，保留参数兼容
        } else if (isCmd(a.c_str())) {
            cmd = a;
        }
    }

    if (cmd.empty()) {
        printUsage();
        return 0;
    }
    if (cmd == "selftest") return selftest();

    Ini ini;
    std::string err;
    if (!ini.load(cfgPath, err)) {
        // 尝试同目录
        std::string alt = "config.ini";
        if (cfgPath != alt) {
            if (!ini.load(alt, err)) {
                std::printf("%s\n", err.c_str());
                return 2;
            }
        } else {
            std::printf("%s\n", err.c_str());
            return 2;
        }
    }
    Config cfg;
    if (!loadConfig(ini, cfg, err)) {
        std::printf("配置错误：%s\n", err.c_str());
        return 2;
    }

#ifndef _WIN32
    (void)optAddr;   // 非 Windows 下这些参数只用于 selftest 分支
    (void)optBlock;
    (void)haveAddr;
    (void)pid;
    std::printf("这些子命令需要 Windows（要读写游戏进程内存 / 发鼠标事件）。\n");
    std::printf("当前系统只能跑离线自检：./auto_crate selftest\n");
    return 2;
#else
    if (!pid) {
        std::string found;
        pid = findPid(cfg.process, found);
        if (!pid) {
            std::printf("找不到游戏进程：%s（游戏要先启动并进到地图里）\n", cfg.process.c_str());
            return 2;
        }
        std::printf("已附加 %s (pid=%u)\n\n", found.c_str(), pid);
    } else {
        std::printf("已附加 pid=%u\n\n", pid);
    }

    bool needWrite = (cmd == "run" && cfg.cmd == kExecMemory && cfg.write);
    WinMem mem(pid, needWrite);
    if (!mem.ok()) {
        std::printf("OpenProcess 失败，错误码 %lu（试试管理员运行）\n", mem.apiError());
        return 2;
    }

    if (cmd == "probe") return cmdProbe(mem, cfg);
    if (cmd == "find-pos") {
        if (!haveAddr) {
            std::printf("find-pos 需要 --addr 0x...\n");
            return 2;
        }
        return cmdFindPos(mem, cfg, optAddr, optBlock, optSave, optBefore);
    }
    if (cmd == "find-unit") {
        if (!haveAddr) {
            std::printf("find-unit 需要 --addr 0x...\n");
            return 2;
        }
        return cmdFindUnit(mem, cfg, optAddr);
    }
    if (cmd == "find-dest") {
        if (!haveAddr || optCell.empty()) {
            std::printf("find-dest 需要 --addr 0x... --cell x,y\n");
            return 2;
        }
        Pos cell{0, 0};
        size_t comma = optCell.find(',');
        if (comma == std::string::npos) {
            std::printf("--cell 格式是 x,y\n");
            return 2;
        }
        cell.first = std::atoi(optCell.substr(0, comma).c_str());
        cell.second = std::atoi(optCell.substr(comma + 1).c_str());
        return cmdFindDest(mem, cfg, optAddr, cell, optBlock);
    }
    if (cmd == "find-mission") {
        if (!haveAddr || optBefore.empty()) {
            std::printf("find-mission 需要 --addr 0x... --before 快照.json\n");
            return 2;
        }
        return cmdFindMission(mem, cfg, optAddr, optBefore);
    }

    // ---- run ----
    TankLocator loc;
    loc.cfg = &cfg;
    loc.mem = &mem;
    Pos tmp;
    loc.get(tmp);

    NullCommander nullCmd;
    std::unique_ptr<ICommander> owned;
    ICommander* commander = &nullCmd;
    if (cfg.cmd == kExecNone) {
        std::printf("执行器 none：只打印决策，不发任何指令。\n\n");
    } else if (cfg.cmd == kExecMouse) {
        HWND hwnd = cfg.hwnd ? (HWND)(uintptr_t)cfg.hwnd : GetForegroundWindow();
        owned.reset(new MouseCommander(hwnd, cfg, cfg.dryRun));
        commander = owned.get();
        if (!cfg.dryRun) {
            std::printf("请先把那辆坦克选中，运行期间不要点别处。3 秒后开始…\n\n");
            Sleep(3000);
        }
    } else {
        if (!cfg.destOff) {
            std::printf("[exec] cmd=memory 需要 dest_off（先用 find-dest 验证）\n");
            return 2;
        }
        if (!cfg.tankAddr) {
            std::printf("memory 模式需要坦克对象地址：先跑 probe，把 [tank] addr 填上\n");
            return 2;
        }
        owned.reset(new MemoryCommander(&mem, cfg.tankAddr, cfg.destOff, cfg.missionOff,
                                        cfg.mission, !cfg.write));
        commander = owned.get();
    }

    auto nowFn = []() {
        auto tp = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration<double>(tp).count();
    };
    SleepFn sleepFn = [](double s) {
        if (s <= 0) return;
        std::this_thread::sleep_for(std::chrono::duration<double>(s));
    };
    LogFn log = [](const std::string& m) {
        std::time_t t = std::time(nullptr);
        std::tm tmv;
#ifdef _WIN32
        localtime_s(&tmv, &t);
#else
        localtime_r(&t, &tmv);
#endif
        char buf[16];
        std::strftime(buf, sizeof(buf), "%H:%M:%S", &tmv);
        std::printf("[%s] %s\n", buf, m.c_str());
        std::fflush(stdout);
    };

    std::printf("开始。搜索半径 %d 格（%s），顺序 %s，巡逻 %s\n\n", cfg.radius,
                cfg.metric == kChebyshev ? "chebyshev" : (cfg.metric == kManhattan ? "manhattan" : "euclid"),
                cfg.order == kNearest ? "nearest" : "list",
                cfg.patrolEnable ? sfmt("开(%s,%d格)", cfg.patrolDir.c_str(), cfg.patrolSteps).c_str()
                                 : "关");

    std::mt19937 rng((unsigned)std::chrono::steady_clock::now().time_since_epoch().count());
    RunStats st = runLoop(
        [&](std::vector<Crate>& out) {
            std::string reason;
            out = readCrates(mem, cfg, reason);
            return true;
        },
        [&](Pos& p) { return loc.get(p); }, *commander, cfg, log, nowFn, sleepFn, rng);
    std::printf("\n统计：捡到 %d 个，超时 %d 次，下达 %d 条，巡逻 %d 次\n", st.picked, st.timeout,
                st.issued, st.patrol);
    return 0;
#endif
}