
cmake_minimum_required(VERSION 3.20)
project(ATank LANGUAGES CXX)

# 确保是 32 位构建
if (NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "必须使用 32 位工具链，请检查环境变量或编译器")
endif()

add_library(ATank SHARED
    Tankkx.cpp
    version.rc
)

set_target_properties(ATank PROPERTIES
    OUTPUT_NAME "ATank"
    PREFIX ""
)
