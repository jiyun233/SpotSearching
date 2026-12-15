cmake_minimum_required(VERSION 3.28)

project(SpotSearching
    VERSION 0.1.0
    DESCRIPTION "Native Windows search launcher (C17 core + C++20 WinUI 3 shell)"
    LANGUAGES C CXX)

# ENCODING AUTO can decode UTF-8 MSVC diagnostics through the system ANSI code page.
# Ninja matches /showIncludes prefixes byte for byte; preserve the compiler's bytes
# so header edits cannot silently leave objects with incompatible class layouts.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND CMAKE_GENERATOR MATCHES "^Ninja")
    set(spot_probe_dir "${CMAKE_BINARY_DIR}/CMakeFiles/SpotShowIncludes")
    file(MAKE_DIRECTORY "${spot_probe_dir}")
    file(WRITE "${spot_probe_dir}/header.h" "\n")
    file(WRITE "${spot_probe_dir}/main.c" "#include \"header.h\"\nint main(void) { return 0; }\n")
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /c main.c
        WORKING_DIRECTORY "${spot_probe_dir}"
        OUTPUT_VARIABLE spot_probe_output
        ERROR_VARIABLE spot_probe_error
        RESULT_VARIABLE spot_probe_result
        ENCODING NONE)
    if(spot_probe_result EQUAL 0 AND spot_probe_output MATCHES
       "(^|\n)([^:\n][^:\n]+:[^:\n]*[^: \n][^: \n]:?[ \t]+)([A-Za-z]:\\\\|\\./|\\.\\\\|/)")
        set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}")
    else()
        message(FATAL_ERROR "Cannot detect MSVC header dependencies: ${spot_probe_output}${spot_probe_error}")
    endif()
endif()

if(NOT WIN32)
    message(WARNING "SpotSearching 仅支持 Windows；当前平台只能构建可移植的 C 核心与测试。")
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 统一输出目录，供 apps/launcher/SpotSearching.vcxproj 通过 SpotBuildDir 引用。
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

option(SPOT_BUILD_TESTS "构建单元测试（CTest + GoogleTest）" ON)
option(SPOT_WARNINGS_AS_ERRORS "把编译警告视为错误（CI 开启）" OFF)

if(WIN32 AND NOT MSVC)
    message(STATUS
        "非 MSVC 工具链：本项目的官方构建使用 MSVC（见 AGENTS.md 技术决策）。"
        "CLion 请在 CMake 配置中选择 Visual Studio 工具链，或直接启用 CMakePresets。")
endif()

# 源码含中文注释与中文字符串字面量，必须显式声明源与执行字符集为 UTF-8。
if(MSVC)
    add_compile_options(/utf-8)
endif()

# 全项目统一的告警基线。新增目标必须调用本函数，避免各模块告警等级漂移。
function(spot_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /Zc:__cplusplus)
        if(SPOT_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(SPOT_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# vcpkg 的 x64-windows 三件套是动态库，可执行文件旁必须有同名 DLL。
function(spot_copy_runtime_dlls target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy -t $<TARGET_FILE_DIR:${target}> $<TARGET_RUNTIME_DLLS:${target}>
        COMMAND_EXPAND_LISTS
        VERBATIM)
endfunction()

add_subdirectory(core)

if(WIN32)
    add_subdirectory(platform/windows)
    add_subdirectory(services)
    add_subdirectory(ui)
    add_subdirectory(plugins)

    # 仅用于 IDE 索引：WinUI 外壳本身由 MSBuild 构建
    add_subdirectory(apps)
endif()

if(SPOT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
