// SelectionProbe.cpp — v1.0.0 (2026-12-09)
// 用于诊断红警2框选单位时的寄存器与内存状态
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstdio>
// 定义 REGISTERS 结构体，用于接收 Syringe 传入的寄存器快照
struct REGISTERS {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, eip;

    uint32_t EAX() const { return eax; }
    void EAX(uint32_t v) { eax = v; }
    uint32_t ECX() const { return ecx; }
    void ECX(uint32_t v) { ecx = v; }
    uint32_t EDX() const { return edx; }
    void EDX(uint32_t v) { edx = v; }
    uint32_t EBX() const { return ebx; }
    void EBX(uint32_t v) { ebx = v; }
    uint32_t ESP() const { return esp; }
    void ESP(uint32_t v) { esp = v; }
    uint32_t EBP() const { return ebp; }
    void EBP(uint32_t v) { ebp = v; }
    uint32_t ESI() const { return esi; }
    void ESI(uint32_t v) { esi = v; }
    uint32_t EDI() const { return edi; }
    void EDI(uint32_t v) { edi = v; }
    uint32_t EIP() const { return eip; }
    void EIP(uint32_t v) { eip = v; }
};
// ============================================================
// 地址定义（基于你提供的 CE 截图）
// ============================================================
static constexpr uintptr_t kHookAddr     = 0x005F44DD; // 执行完 mov 后的下一条指令
static constexpr uintptr_t kGlobalIndex  = 0x00A8ECC8; // 你截图里的全局变量
static constexpr uintptr_t kGlobalTankPtr= 0x00A8ECBC; // 下面指令紧接着读的全局变量

// 日志相关
static char g_logPath[MAX_PATH] = {0};
static volatile LONG g_logReady = 0;
static volatile LONG g_hits = 0;

static void EnsureLogPath() {
    if (InterlockedCompareExchange(&g_logReady, 1, 0) != 0) return;
    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* slash = strrchr(exe, '\\');
    if (slash) *(slash + 1) = '\0';
    std::snprintf(g_logPath, MAX_PATH, "%sSelectionProbe.log", exe);
    InterlockedExchange(&g_logReady, 2);
}

static void RawLog(const char* text) {
    EnsureLogPath();
    if (!g_logPath[0]) return;
    HANDLE h = CreateFileA(g_logPath, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st; GetLocalTime(&st);
    char line[512];
    int n = std::snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s\r\n",
                          st.wHour, st.wMinute, st.wSecond, text);
    if (n > 0) {
        DWORD written = 0;
        WriteFile(h, line, (DWORD)n, &written, nullptr);
    }
    CloseHandle(h);
}

// ============================================================
// Hook 回调
// ============================================================
extern "C" __declspec(dllexport) DWORD __stdcall ATank_OnCrateLoop(REGISTERS* R)  {
    // 注意：你需要用 Ares/Syringe 的 REGISTERS 结构。
    // 如果没有头文件，这里为了编译通过，我们用偏移直接读。
    // 标准 Syringe REGISTERS: eax, ecx, edx, ebx, esp, ebp, esi, edi, eip (各占 4 字节)
    uint32_t* R = (uint32_t*)R_ptr;
    uint32_t eax = R[0], ecx = R[1], edx = R[2], ebx = R[3], esi = R[6], edi = R[7];

    const LONG count = InterlockedIncrement(&g_hits);
    
    // 为了不刷屏，每秒最多打印几次，或者只打印发生变化的
    static DWORD lastTick = 0;
    static uint32_t lastEcx = 0xFFFF, lastEdx = 0xFFFF;
    DWORD now = GetTickCount();
    
    // 只有在数量变化，或者每 500ms 打印一次，避免日志爆掉
    if (edx != lastEdx || ecx != lastEcx || (now - lastTick > 500)) {
        lastEcx = ecx;
        lastEdx = edx;
        lastTick = now;

        uint32_t idxVal = 0;
        uint32_t tankPtr = 0;
        __try {
            idxVal = *(uint32_t*)kGlobalIndex;
            tankPtr = *(uint32_t*)kGlobalTankPtr;
        } __except(EXCEPTION_EXECUTE_HANDLER) {}

        char b[256];
        std::snprintf(b, sizeof(b),
                      "sel: EAX=%08X ECX=%08X EDX=%08X ESI=%08X EDI=%08X | [00A8ECC8]=%08X [00A8ECBC]=%08X (hits:%d)",
                      eax, ecx, edx, esi, edi, idxVal, tankPtr, count);
        RawLog(b);
    }

    // 我们的 Hook 长度将覆盖 2 字节，EIP 跳回 0x005F44DF
    return 0x005F44DF; 
}

// ============================================================
// 安装 Hook
// ============================================================
static bool InstallHook() {
    unsigned char expected[] = { 0x7D, 0x18 }; // jnl 005F44F7
    unsigned char cur[2] = {0};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)kHookAddr, cur, 2, &got) || got != 2) {
        RawLog("install: 读取失败");
        return false;
    }
    if (memcmp(cur, expected, 2) != 0) {
        char b[128];
        std::snprintf(b, sizeof(b), "install: 特征不匹配 %02X %02X", cur[0], cur[1]);
        RawLog(b);
        return false;
    }

    if (cur[0] == 0xE9) {
        RawLog("install: 已经 Hook");
        return true;
    }

    DWORD oldProt = 0;
    if (!VirtualProtect((void*)kHookAddr, 2, PAGE_EXECUTE_READWRITE, &oldProt)) return false;

    // 构造 E9 rel32（5 字节太长，这里我们用短跳转不好实现跨大地址）
    // 最好在代码洞里找 5 字节，或者直接用简单粗暴的 5 字节 E9 覆盖。
    // 注意：覆盖 5 字节会覆盖 0x005F44DD, DF, E1, E3, E5 处的指令！
    // 根据你的截图，0x005F44DD 是 jnl 2 字节，0x005F44DF 是 mov 6 字节。
    // 为了安全，我们不应该覆盖 5 字节，而是用 2 字节短跳转（如果距离够近）或 5 字节覆盖后修复。
    
    // 这里给出最稳妥的 6 字节覆盖法：
    // 覆盖 0x005F44DD (jnl, 2字节) 和 0x005F44DF (mov, 6字节) 总共 8 字节。
    // 我们先注释掉这部分，因为需要手动修复这 8 字节。
    
    return false; // 请看下方的替代安装方案
}

BOOL APIENTRY DllMain(HMODULE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        EnsureLogPath();
        RawLog("load: SelectionProbe 已注入");
        // InstallHook(); 
    }
    return TRUE;
}
