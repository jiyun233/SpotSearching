find_package(yyjson CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)

add_library(spot_core STATIC
    src/common/status.c
    src/common/str.c
    src/common/utf8.c
    src/common/pinyin.c
    src/common/log.c
    src/search/matcher.c
    src/search/result.c
    src/search/scorer.c
    src/search/engine.c
    src/cache/query_cache.c
    src/index/index.c
    src/index/file_index.c
    src/scheduler/thread_pool.c
    src/config/config.c
    src/history/history.c
)

# 公开头文件不参与编译，但登记进 target 让 IDE（CLion）能正确归属与导航。
target_sources(spot_core PRIVATE
    include/spot/common/status.h
    include/spot/common/str.h
    include/spot/common/utf8.h
    include/spot/common/pinyin.h
    include/spot/common/log.h
    include/spot/search/matcher.h
    src/search/matcher_internal.h
    include/spot/search/result.h
    include/spot/search/scorer.h
    include/spot/search/engine.h
    include/spot/cache/query_cache.h
    include/spot/index/index.h
    include/spot/index/file_index.h
    include/spot/scheduler/thread_pool.h
    include/spot/config/config.h
    include/spot/history/history.h
)

target_include_directories(spot_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# yyjson / sqlite3 为私有实现细节，不出现在 core 的公开头文件中。
# vcpkg 导出的目标是 yyjson::yyjson 与 unofficial::sqlite3::sqlite3（x64-windows 下为动态库）。
target_link_libraries(spot_core PRIVATE yyjson::yyjson unofficial::sqlite3::sqlite3)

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
target_sources(spot_core_cpp INTERFACE cpp/include/spot/core/interop.hpp)
target_link_libraries(spot_core_cpp INTERFACE spot_core)
