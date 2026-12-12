cmake_minimum_required(VERSION 3.16)
project(BoxReader LANGUAGES CXX)

# ---------------------------------------------------------------------------
#  BoxReader.dll  —— 必须编译成 32 位（x86）DLL：gamemd.exe 是 32 位进程。
#    VS 生成器：cmake -S . -B build -G "Visual Studio 17 2022" -A Win32
#    MinGW     ：cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++
# ---------------------------------------------------------------------------

add_library(BoxReader SHARED src/BoxReader.cpp)

set_target_properties(BoxReader PROPERTIES
    OUTPUT_NAME "BoxReader"
    PREFIX ""              # MinGW 下默认会加 "lib" 前缀，去掉
    SUFFIX ".dll"
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

# 静态链接 CRT，避免目标机器缺少 VC++ 运行库
set_property(TARGET BoxReader PROPERTY
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if (MSVC)
    target_compile_options(BoxReader PRIVATE
        /W4 /permissive- /utf-8 /EHsc /guard:cf-
    )
    target_link_options(BoxReader PRIVATE /SUBSYSTEM:WINDOWS /DYNAMICBASE:NO)
else()
    # MinGW（在 Linux/Windows 上用 i686-w64-mingw32-g++ 交叉编译）
    target_compile_options(BoxReader PRIVATE -Wall -Wextra -municode-)
    target_link_options(BoxReader PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# 编译产物旁同时输出 .inj，方便直接拷进游戏目录
add_custom_command(TARGET BoxReader POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/BoxReader.dll.inj"
            "$<TARGET_FILE_DIR:BoxReader>/BoxReader.dll.inj"
    COMMENT "Copying BoxReader.dll.inj next to the DLL"
)