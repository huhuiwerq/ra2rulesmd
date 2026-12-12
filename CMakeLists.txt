cmake_minimum_required(VERSION 3.16)

set(BOXREADER_VERSION "1.0.7")
project(BoxReader VERSION ${BOXREADER_VERSION} LANGUAGES CXX)

add_library(BoxReader SHARED
    src/BoxReader.cpp
    BoxReader.def          # ← 关键：显式加入 .def
)

set_target_properties(BoxReader PROPERTIES
    OUTPUT_NAME "BoxReader"
    PREFIX ""
    SUFFIX ".dll"
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

target_compile_definitions(BoxReader PRIVATE
    BOXREADER_VERSION_STR="${BOXREADER_VERSION}")

set_property(TARGET BoxReader PROPERTY
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if (MSVC)
    target_compile_options(BoxReader PRIVATE /W4 /permissive- /utf-8 /EHsc)
elseif (MINGW)
    target_compile_options(BoxReader PRIVATE -Wall -Wextra)
    target_link_options(BoxReader PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# .inj 拷贝：先确认源文件存在，避免静默失败
set(BOXREADER_INJ "${CMAKE_CURRENT_SOURCE_DIR}/BoxReader.dll.inj")
if (EXISTS "${BOXREADER_INJ}")
    add_custom_command(TARGET BoxReader POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${BOXREADER_INJ}"
                "$<TARGET_FILE_DIR:BoxReader>/$<TARGET_FILE_NAME:BoxReader>.inj"
        COMMENT "Copying BoxReader.dll.inj next to the DLL")
else()
    message(WARNING "BoxReader.dll.inj 不在 ${CMAKE_CURRENT_SOURCE_DIR}，build 目录将没有 .inj")
endif()
