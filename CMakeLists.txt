# ============================================================================
#  CMakeLists.txt  ——  BoxReader v1.0.0 构建脚本
#  Version : 1.0.0
#
#  产物：BoxReader_v1.0.0.dll（32 位）+ 同名 .inj 钩子清单
#
#  推荐构建（不依赖 VS 生成器名字，Actions 与本机通用）：
#     call "<VS路径>\VC\Auxiliary\Build\vcvarsall.bat" x86
#     cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
#     cmake --build build
#
#  也可以用 VS 生成器（需要本机确实装了对应版本）：
#     cmake -S . -B build -G "Visual Studio 17 2022" -A Win32
#     cmake --build build --config Release
# ============================================================================
cmake_minimum_required(VERSION 3.16)

set(BOXREADER_VERSION "1.0.0")
project(BoxReader VERSION ${BOXREADER_VERSION} LANGUAGES CXX)

# 必须编译成 32 位（x86）DLL：gamemd.exe 是 32 位进程
add_library(BoxReader SHARED src/BoxReader_v${BOXREADER_VERSION}.cpp)

set_target_properties(BoxReader PROPERTIES
    OUTPUT_NAME "BoxReader_v${BOXREADER_VERSION}"
    PREFIX ""              # MinGW 下默认会加 "lib" 前缀，去掉
    SUFFIX ".dll"
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

target_compile_definitions(BoxReader PRIVATE
    BOXREADER_VERSION_STR="${BOXREADER_VERSION}")

# 静态链接 CRT（/MT），避免目标机器缺少 VC++ 运行库
set_property(TARGET BoxReader PROPERTY
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if (MSVC)
    target_compile_options(BoxReader PRIVATE /W4 /permissive- /utf-8 /EHsc)
elseif (MINGW)
    # 在 Linux 上用 i686-w64-mingw32-g++ 交叉编译时走这里
    target_compile_options(BoxReader PRIVATE -Wall -Wextra)
    target_link_options(BoxReader PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# 把 .inj 拷成 "<DLL 全名>.inj"（即 BoxReader_v1.0.0.dll.inj），
# Syringe 按 "DLL 路径 + .inj" 读取，名字必须与 DLL 严格配套。
add_custom_command(TARGET BoxReader POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/BoxReader_v${BOXREADER_VERSION}.dll.inj"
            "$<TARGET_FILE_DIR:BoxReader>/$<TARGET_FILE_NAME:BoxReader>.inj"
    COMMENT "Copying .inj next to BoxReader_v${BOXREADER_VERSION}.dll"
)