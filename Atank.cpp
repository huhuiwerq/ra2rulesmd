// Atank.cpp — v1.0.0 (2026-12-09)
// 红警2 Ares 框选坦克寄存器/内存状态探测 DLL

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstdio>

// ============================================================
// 1. 定义 REGISTERS 结构体（用于接收 Syringe 传入的寄存器快照）
// ============================================================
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
// 2. 地址与常量定义（基于 CE 截图）
// ============================================================
static constexpr uintptr_t kHookAddr     = 0x005F44DD; // 执行完 mov 后的下一条指令
static constexpr uintptr_t kGlobalIndex  = 0x00A8ECC8; // 全局变量：索引
static constexpr uintptr_t kGlobalTankPtr= 0x00A8ECBC; // 全局变量：疑似坦克指针

// ============================================================
// 3. 日志相关
// ============================================================
static char g_logPath[MAX_PATH] = {0};
static volatile LONG g_logReady = 0;
static volatile LONG g_hits = 0;

static void EnsureLogPath() {
    if (InterlockedCompareExchange(&g_logReady, 1, 0) != 0) return;
    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* slash = strrchr(exe, '\\');
    if (slash) *(slash + 1) = '\0';
    snprintf(g_logPath, MAX_PATH, "%sATank.log", exe);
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
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s\r\n",
                     st.wHour, st.wMinute, st.wSecond, text);
    if (n > 0) {
        DWORD written = 0;
        WriteFile(h, line, (DWORD)n, &written, nullptr);
    }
    CloseHandle(h);
}

// ============================================================
// 4. Hook 回调函数
// ============================================================
extern "C" __declspec(dllexport) DWORD __stdcall ATank_OnCrateLoop(REGISTERS* R) {
    // 直接从 R 结构体中取出寄存器值
    uint32_t eax = R->EAX();
    uint32_t ecx = R->ECX();
    uint32_t edx = R->EDX();
    uint32_t esi = R->ESI();
    uint32_t edi = R->EDI();

    const LONG count = InterlockedIncrement(&g_hits);

    // 节流：每秒最多打印几次，或数量变化时打印
    static DWORD lastTick = 0;
    static uint32_t lastEcx = 0xFFFF, lastEdx = 0xFFFF;
    DWORD now = GetTickCount();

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
        snprintf(b, sizeof(b),
                 "sel: EAX=%08X ECX=%08X EDX=%08X ESI=%08X EDI=%08X | [00A8ECC8]=%08X [00A8ECBC]=%08X (hits:%d)",
                 eax, ecx, edx, esi, edi, idxVal, tankPtr, count);
        RawLog(b);
    }

    // 如果原代码中有 jnl 判断（jnl 005F44F7）
    // 当 eax >= ecx 时，需要跳转到 005F44F7
    if ((int)eax >= (int)ecx) {
        return 0x005F44F7;
    }

    // 模拟执行被覆盖的指令：mov ecx, [00A8ECBC]
    // 因为我们在回调中无法直接修改寄存器，需要先读取到 ecx_val
    uint32_t ecx_val = 0;
    __try {
        ecx_val = *(uint32_t*)kGlobalTankPtr;
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    
    // 更新 ECX 寄存器
    R->ECX(ecx_val);

    // 跳转到被覆盖指令的后一条指令（0x005F44E5）
    return 0x005F44E5;
}

// ============================================================
// 5. DllMain
// ============================================================
BOOL APIENTRY DllMain(HMODULE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        EnsureLogPath();
        RawLog("load: ATank v1.0.0 已注入");
    }
    return TRUE;
}
