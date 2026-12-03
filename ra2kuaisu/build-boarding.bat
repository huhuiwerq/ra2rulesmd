@echo off
setlocal enabledelayedexpansion
rem ============================================================================
rem  build-boarding.bat  ——  在有 Visual Studio 的 Windows 上本地编译
rem  用法：把本文件、BoardingDistance.cpp 和 YRpp 目录放在同一个文件夹，
rem        双击运行。产物 BoardingDistance.dll 出现在当前目录。
rem ============================================================================

set "ROOT=%~dp0"
cd /d "%ROOT%"

if not exist "BoardingDistance.cpp" (
  echo [错误] 找不到 BoardingDistance.cpp
  goto :fail
)
if not exist "YRpp\YRPP.h" (
  echo [错误] 找不到 YRpp\YRPP.h
  echo         请先 git clone --depth 1 https://github.com/ra2diy/YRpp.git YRpp
  goto :fail
)
if not exist "YRpp\Syringe.h" (
  echo [错误] 找不到 YRpp\Syringe.h
  goto :fail
)

rem ---- 修补 YRpp 上游笔误：DLLCreateArray 漏了包展开（Memory.h 第 198 行）----
powershell -NoProfile -Command ^
  "$p='YRpp\Memory.h'; $t=Get-Content $p -Raw; $n=$t -replace 'std::forward<TArgs>\(args\)\)','std::forward<TArgs>(args)...)'; if ($n -eq $t) { Write-Host '[提示] Memory.h 已是修补后状态' } else { Set-Content -Path $p -Value $n -NoNewline; Write-Host '[修补] Memory.h 已补 ...' }"

rem ---- 定位 vcvars32 ----
set "VCVARS="
for %%E in (2022 2019 2017) do (
  if not defined VCVARS if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\Community\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\Community\VC\Auxiliary\Build\vcvars32.bat"
  if not defined VCVARS if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\Professional\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\Professional\VC\Auxiliary\Build\vcvars32.bat"
  if not defined VCVARS if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\Enterprise\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\Enterprise\VC\Auxiliary\Build\vcvars32.bat"
  if not defined VCVARS if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\BuildTools\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\%%E\BuildTools\VC\Auxiliary\Build\vcvars32.bat"
)
if not defined VCVARS (
  echo [错误] 没找到 vcvars32.bat，请装 VS 2019/2022 的 C++ 桌面开发工作负载
  goto :fail
)

echo [信息] 使用 %VCVARS%
call "%VCVARS%" >nul
if errorlevel 1 goto :fail

if exist BoardingDistance.dll del /q BoardingDistance.dll
if exist *.obj del /q *.obj

set "CLARGS=/nologo /LD /O2 /MT /std:c++20 /EHsc /utf-8 /bigobj /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /I YRpp BoardingDistance.cpp /Fe:BoardingDistance.dll /link /MACHINE:X86"

echo [信息] cl %CLARGS%
cl %CLARGS%
if errorlevel 1 goto :fail
if not exist BoardingDistance.dll goto :fail

echo.
echo [成功] BoardingDistance.dll 已生成
echo        连同 BoardingDistance.ini 与 BoardingDistance.dll.inj 一起放进游戏根目录
goto :eof

:fail
echo.
echo [失败] 详见上方编译输出
exit /b 1