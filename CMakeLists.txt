cmake_minimum_required(VERSION 3.20)
project(ATank LANGUAGES CXX)

# 确保是 32 位构建
if (NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "必须使用 32 位工具链，请在配置时加上 -A Win32")
endif()

add_library(ATank SHARED
    CrateScanner.cpp   # 请确保你的 .cpp 文件名与此一致
    version.rc         # 如果有的话
)

set_target_properties(ATank PROPERTIES
    OUTPUT_NAME "ATank"
    PREFIX ""
)
