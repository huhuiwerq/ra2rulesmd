@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"

echo ============================================================
echo   GrizzlyCrateBot  -  32 位 DLL 一键编译
echo   需要：Visual Studio 2019/2022（含"使用 C++ 的桌面开发"）
echo ============================================================
echo.

rem ---------- 1. 找 YRpp ----------
set "YRPP="
if exist "%CD%\YRpp\YRPP.h"      set "YRPP=%CD%\YRpp"
if not defined YRPP if exist "%CD%\..\YRpp\YRPP.h" set "YRPP=%CD%\..\YRpp"
if not defined YRPP if exist "%CD%\..\..\YRpp\YRPP.h" set "YRPP=%CD%\..\..\YRpp"

if not defined YRPP (
    where git >nul 2>nul
    if errorlevel 1 (
        echo [错误] 找不到 YRpp，本机也没有 git。
        echo        请手动下载 https://github.com/ra2diy/YRpp
        echo        解压后把 YRPP.h 所在的文件夹改名为 YRpp，放在本脚本旁边。
        goto :fail
    )
    echo [1/4] 正在下载 YRpp ^(浅克隆^) ...
    git clone --depth 1 https://github.com/ra2diy/YRpp.git YRpp
    if errorlevel 1 (
        echo [错误] YRpp 下载失败。请手动下载后用文件夹 YRpp 放在本脚本旁边。
        goto :fail
    )
    set "YRPP=%CD%\YRpp"
)
echo [1/4] YRpp: %YRPP%

rem ---------- 2. 找 Visual Studio ----------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [错误] 没找到 vswhere.exe，说明本机没装 Visual Studio。
    echo        请安装 VS2019 或 VS2022，勾选"使用 C++ 的桌面开发"。
    goto :fail
)

set "VSPATH="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
    echo [错误] 找到 VS，但没有 x86 ^(Win32^) C++ 工具集。
    echo        请在 VS 安装器里补勾"MSVC v143 x86/x64 生成工具"。
    goto :fail
)
echo [2/4] VS: %VSPATH%

call "%VSPATH%\VC\Auxiliary\Build\vcvars32.bat" >nul
if errorlevel 1 (
    echo [错误] 初始化 x86 编译环境失败。
    goto :fail
)

rem ---------- 3. 编译 ----------
echo [3/4] 编译 GrizzlyCrateBot.cpp ...
cl /nologo /LD /O2 /MT /std:c++17 /EHsc /utf-8 /bigobj /D_CRT_SECURE_NO_WARNINGS /DNDEBUG ^
   /I "%YRPP%" GrizzlyCrateBot.cpp /Fe:GrizzlyCrateBot.dll ^
   /link /MACHINE:X86
if errorlevel 1 (
    echo.
    echo [错误] 编译失败。按报错处理：
    echo   1. 提示找不到 YRPP.h  -^> YRpp 目录不对，或用 /I 指到正确位置
    echo   2. 提示找不到 Syringe.h -^> 把 Phobos 的 src 目录也加进来：
    echo      cl ... /I "%YRPP%" /I "路径\Phobos\src" ...
    echo   3. 提示某个成员或方法不存在 -^> YRpp 版本差异，把报错行发出来
    goto :fail
)
del /q *.obj *.exp *.lib >nul 2>nul

rem ---------- 4. 落地 ----------
if exist "%CD%\gamemd.exe" (
    copy /y GrizzlyCrateBot.ini "%CD%" >nul
    copy /y "GrizzlyCrateBot.dll.inj" "%CD%" >nul
    echo [4/4] 已检测到 gamemd.exe，DLL 与 ini/inj 就在当前目录，可直接启动游戏。
) else (
    echo [4/4] 编译完成：GrizzlyCrateBot.dll
    echo        请把 DLL、GrizzlyCrateBot.ini、GrizzlyCrateBot.dll.inj 一起复制到游戏根目录
    echo        ^(与 gamemd.exe、Ares.dll 同级^)。
)

echo.
echo 完成。DLL 大小与时间：
dir GrizzlyCrateBot.dll | findstr /i "GrizzlyCrateBot.dll"
echo.
echo 首次测试务必保持 ini 里 Dispatch=0（只写日志、不动车），
echo 先确认 GrizzlyCrateBot.log 里的箱子坐标是对的，再改 Dispatch=1。
pause
exit /b 0

:fail
echo.
echo 编译未完成，请按上面的提示处理后重跑本脚本。
pause
exit /b 1