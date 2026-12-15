find_package(spdlog CONFIG REQUIRED)

add_library(spot_platform STATIC
    src/paths.cpp
    src/shell.cpp
    src/shell_events.cpp
    src/utf.cpp
    src/logging.cpp
    src/file_catalog.cpp
    src/file_preview.cpp
    src/privileged_index.cpp
    src/windows_search.cpp
    src/http_client.cpp
    src/credential_store.cpp
    src/child_process.cpp
    src/crypto.cpp
    src/diagnostics.cpp
)

# 头文件不编译，仅登记进 target 供 IDE 归属
target_sources(spot_platform PRIVATE
    include/spot/platform/paths.h
    include/spot/platform/file_catalog.h
    include/spot/platform/file_preview.h
    include/spot/platform/privileged_index.h
    include/spot/platform/utf.h
    include/spot/platform/logging.h
    include/spot/platform/shell.h
    include/spot/platform/shell_events.h
    include/spot/platform/windows_search.h
    include/spot/platform/http_client.h
    include/spot/platform/credential_store.h
    include/spot/platform/child_process.h
    include/spot/platform/crypto.h
    include/spot/platform/diagnostics.h
)

target_include_directories(spot_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(spot_platform
    PUBLIC spot_core_cpp
    PRIVATE spdlog::spdlog shell32 ole32 oleaut32 oledb user32 advapi32 winhttp ws2_32 bcrypt wintrust dbghelp
)

target_compile_definitions(spot_platform PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00
)

spot_enable_warnings(spot_platform)
