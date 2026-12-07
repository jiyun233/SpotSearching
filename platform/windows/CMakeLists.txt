find_package(spdlog CONFIG REQUIRED)

add_library(spot_platform STATIC
    src/paths.cpp
    src/shell.cpp
    src/utf.cpp
    src/logging.cpp
)

target_include_directories(spot_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(spot_platform
    PUBLIC spot_core
    PRIVATE spdlog::spdlog shell32 ole32
)

target_compile_definitions(spot_platform PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00
)

spot_enable_warnings(spot_platform)
