find_package(yyjson CONFIG REQUIRED)

add_library(spot_core STATIC
    src/common/status.c
    src/common/str.c
    src/common/utf8.c
    src/common/log.c
    src/search/matcher.c
    src/search/result.c
    src/search/scorer.c
    src/search/engine.c
    src/cache/query_cache.c
    src/scheduler/thread_pool.c
    src/config/config.c
)

target_include_directories(spot_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# yyjson 为私有实现细节，不出现在 core 的公开头文件中。
# vcpkg 导出的目标是 yyjson::yyjson（x64-windows 下为动态库）。
target_link_libraries(spot_core PRIVATE yyjson::yyjson)

if(WIN32)
    target_link_libraries(spot_core PRIVATE kernel32)
    target_compile_definitions(spot_core PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00
        UNICODE
        _UNICODE
    )
endif()

spot_enable_warnings(spot_core)

# C++20 侧唯一的 C 互操作入口（RAII 封装），header-only。
add_library(spot_core_cpp INTERFACE)
target_include_directories(spot_core_cpp INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/cpp/include)
target_link_libraries(spot_core_cpp INTERFACE spot_core)
