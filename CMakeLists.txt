# ============================================================
#  CMakeLists.txt — 红警2 自动捡宝箱 · Syringe 注入版
#
#  目标产物：32 位的 AutoCrateHook.dll，交给 Syringe 注入 gamemd.exe
#
#  本机构建（Windows + Visual Studio）：
#      cmake -S . -B build -G "Visual Studio 17 2022" -A Win32
#      cmake --build build --config Release
#      → build/out/AutoCrateHook.dll
#
#  本机构建（MinGW-w64，32 位工具链）：
#      cmake -S . -B build -G "MinGW Makefiles"
#      cmake --build build
#
#  GitHub Actions：见 .github/workflows/build-dll.yml
#
#  注：本文件与 AutoCrateHook.cpp / AutoCrate_SyringeCompat.h / AutoCrateHook.def
#      放在同一个目录（仓库根）即可。
# ============================================================

cmake_minimum_required(VERSION 3.20)

# CMP0091：允许用 CMAKE_MSVC_RUNTIME_LIBRARY 控制 /MD 还是 /MT
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()

project(AutoCrateHook VERSION 0.1.0 LANGUAGES CXX)

# ------------------------------------------------------------
#  32 位硬性检查
#  gamemd.exe 是 32 位进程，64 位 DLL 注入一定失败。
#  Visual Studio 生成器默认按宿主机架构走，所以必须显式 -A Win32，
#  这里再兜一道底，避免编出 x64 白跑一趟。
# ------------------------------------------------------------
if(WIN32)
  # 只对“明确是 64 位”报错。
  # 不能写成 elseif(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)：在部分生成器/镜像上
  # 这个变量在 configure 阶段还是空的，空值被当成 0，会误判成“无法确定位数”
  # 而直接 FATAL_ERROR —— 那样会一秒内就失败，且看不到任何编译信息。
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR
      "This DLL must be 32-bit: gamemd.exe is a 32-bit process.\n"
      "Use an x86 toolchain: msvc-dev-cmd arch=x86 / MinGW i686 / -A Win32")
  endif()
  if(CMAKE_GENERATOR_PLATFORM AND NOT CMAKE_GENERATOR_PLATFORM STREQUAL "Win32")
    message(FATAL_ERROR
      "Generator platform is '${CMAKE_GENERATOR_PLATFORM}', but this DLL must be 32-bit (Win32)")
  endif()
else()
  # Linux/macOS 上没有 windows.h，编不出 DLL；允许配置通过，仅仅为了让
  # 编辑器和 CI 的 cmake 步骤能跑通。
  message(STATUS "Not building on Windows: configure-only, AutoCrateHook.dll will not be produced")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ------------------------------------------------------------
#  静态链接 CRT：目标机器不需要安装 VC++ 运行库，
#  对“丢进游戏目录就能用”的 DLL 更合适。
# ------------------------------------------------------------
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

add_library(AutoCrateHook SHARED
  AutoCrateHook.cpp
  AutoCrate_SyringeCompat.h
)

target_include_directories(AutoCrateHook PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

# ------------------------------------------------------------
#  编译 / 链接选项
# ------------------------------------------------------------
if(MSVC)
  target_compile_options(AutoCrateHook PRIVATE
    /utf-8                        # 源码是 UTF-8；少了它中文日志会乱码
    /W3
    /EHsc                         # SafeRead32 / SafeWrite32 的 __try 需要
    /D_CRT_SECURE_NO_WARNINGS
  )

  # 导出表。CMake 会把 .def 作为链接器输入（等价于 /DEF:）。
  # 骨架默认只导出 AutoCrateHook_keep_decl，握手函数在源码里是 #if 0。
  target_sources(AutoCrateHook PRIVATE AutoCrateHook.def)
  set_property(TARGET AutoCrateHook APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/AutoCrateHook.def")

else()
  target_compile_options(AutoCrateHook PRIVATE -Wall -Wextra)
  target_link_options(AutoCrateHook PRIVATE -static)
  # MinGW 默认会给 DLL 加 lib 前缀，这里去掉，保证文件名是 AutoCrateHook.dll
  set_target_properties(AutoCrateHook PROPERTIES PREFIX "")
endif()

if(WIN32)
  target_link_libraries(AutoCrateHook PRIVATE user32)
endif()

# ------------------------------------------------------------
#  产物命名与输出目录
#  多配置生成器（VS）会各自建子目录，这里统一压到 build/out，
#  这样 Actions 里取产物只有一条路径，不用管 Debug/Release。
# ------------------------------------------------------------
set_target_properties(AutoCrateHook PROPERTIES OUTPUT_NAME "AutoCrateHook")

foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set_target_properties(AutoCrateHook PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}/out"
    LIBRARY_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}/out")
endforeach()

# 单配置生成器（Ninja / MinGW Makefiles）
set_target_properties(AutoCrateHook PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out")

# 可选：cmake --install build --prefix <dir> 把 DLL 拷出去
install(TARGETS AutoCrateHook RUNTIME DESTINATION .)