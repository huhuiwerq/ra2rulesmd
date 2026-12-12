// ============================================================================
//  BoxReaderProbe.cpp  ——  BoxReader 诊断探针（32 位控制台程序）
//  Version : 1.0.2
//  配套    : BoxReader.dll
//
//  用途：不经过 Syringe，直接把 BoxReader.dll 加载进一个普通 32 位进程，
//        用来把“DLL 本身加载不了”“DLL 能加载但逻辑不工作”“游戏/启动器问题”
//        这三种情况彻底分开。
//
//  用法：
//    1. 把 BoxReaderProbe.exe 与 BoxReader.dll 放在同一个目录（游戏根目录即可）；
//    2. 双击 BoxReaderProbe.exe（或在 cmd 里运行）；
//    3. 看窗口输出：
//         [OK]  能定位 BoxReader.dll 并 LoadLibrary 成功 -> 再调用导出函数验证
//         [FAIL] LoadLibrary 失败，错误码原样打印
//               126 = 找不到模块 / 依赖缺失
//               193 = 不是有效的 Win32 应用（位数不对）
//               998 = 访问冲突（杀软拦截或文件损坏）
//    4. 退出码：0 成功，1 找不到 DLL，2 加载失败，3 找不到导出函数。
//
//  注意：探针进程名不是 gamemd.exe，所以 BoxReader.dll 不会去读游戏内存，
//        只会在同目录写一份带 “host=BoxReaderProbe.exe” 的 BoxReader.log，
//        证明 DLL 至少能被加载、能跑起自己的线程。
// ============================================================================

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cwchar>

#ifndef BOXREADER_VERSION_STR
#define BOXREADER_VERSION_STR "1.0.2"
#endif

namespace {

constexpr wchar_t kDllName[] = L"BoxReader.dll";

void TrimDir(wchar_t* path) {
    for (int i = static_cast<int>(wcslen(path)) - 1; i >= 0; --i) {
        if (path[i] == L'\\' || path[i] == L'/') { path[i] = L'\0'; break; }
    }
}

}  // namespace

int wmain() {
    SetConsoleOutputCP(CP_UTF8);
    wprintf(L"BoxReaderProbe v%hs\n", BOXREADER_VERSION_STR);
    wprintf(L"==============================================\n");

    wchar_t dir[MAX_PATH] = {0};
    if (GetModuleFileNameW(nullptr, dir, MAX_PATH) == 0) {
        wprintf(L"[FAIL] GetModuleFileNameW 失败，错误码 %lu\n", GetLastError());
        return 1;
    }
    TrimDir(dir);

    wchar_t dllPath[MAX_PATH] = {0};
    swprintf(dllPath, MAX_PATH, L"%s\\%s", dir, kDllName);
    dllPath[MAX_PATH - 1] = L'\0';

    wprintf(L"进程位数 : %s\n", sizeof(void*) == 4 ? L"32-bit" : L"64-bit");
    wprintf(L"DLL 路径 : %ls\n", dllPath);

    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(dllPath, GetFileExInfoStandard, &fad)) {
        wprintf(L"[FAIL] 找不到 %ls（错误码 %lu）\n", kDllName, GetLastError());
        wprintf(L"       把本 exe 与 BoxReader.dll 放在同一目录再试。\n");
        return 1;
    }
    const unsigned long long size =
        (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    wprintf(L"DLL 大小 : %llu 字节\n", size);

    HMODULE mod = LoadLibraryW(dllPath);
    if (!mod) {
        const DWORD err = GetLastError();
        wprintf(L"[FAIL] LoadLibrary 失败，错误码 %lu\n", err);
        if (err == 193)      wprintf(L"       193 = 不是有效的 Win32 应用：DLL 位数不对（必须是 32 位）。\n");
        else if (err == 126) wprintf(L"       126 = 找不到模块：缺少依赖 DLL。\n");
        else if (err == 5)   wprintf(L"       5 = 拒绝访问：杀软拦截或文件只读属性异常。\n");
        else if (err == 998) wprintf(L"       998 = 内存访问无效：文件可能损坏。\n");
        wprintf(L"=> 结论：DLL 本身加载不了，Syringe 注入必然失败，游戏会直接起不来。\n");
        return 2;
    }
    wprintf(L"[OK]   LoadLibrary 成功，模块句柄 0x%p\n", mod);

    typedef int(__stdcall * PFN_SCAN)(int*, int);
    typedef unsigned(__stdcall * PFN_ADDR)();

    auto scan = reinterpret_cast<PFN_SCAN>(GetProcAddress(mod, "BoxReader_Scan"));
    auto addr = reinterpret_cast<PFN_ADDR>(GetProcAddress(mod, "BoxReader_BoxListAddress"));
    if (!scan || !addr) {
        wprintf(L"[FAIL] 找不到导出函数（BoxReader_Scan / BoxReader_BoxListAddress）\n");
        FreeLibrary(mod);
        return 3;
    }
    wprintf(L"[OK]   导出函数可解析\n");
    wprintf(L"       箱子表地址 = 0x%08X（本进程里没有游戏数据，读到 0 属正常）\n", addr());

    int xy[2 * 64] = {0};
    const int n = scan(xy, 64);
    wprintf(L"       BoxReader_Scan 返回 %d\n", n);

    // 给 DLL 的工作线程一点时间把日志刷出来
    Sleep(1500);

    wprintf(L"==============================================\n");
    wprintf(L"[OK]   DLL 可以被正常加载，问题如果仍存在，就不在 DLL 加载环节。\n");
    wprintf(L"       看本目录下的 BoxReader.log：应有一行 host=BoxReaderProbe.exe。\n");

    FreeLibrary(mod);
    return 0;
}
