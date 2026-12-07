add_library(spot_ui STATIC
    src/strings.cpp
    src/launcher_view_model.cpp
)

# 头文件不编译，仅登记进 target 供 IDE 归属
target_sources(spot_ui PRIVATE
    include/spot/ui/strings.h
    include/spot/ui/launcher_view_model.h
)

target_include_directories(spot_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(spot_ui
    PUBLIC spot_services
    PRIVATE spot_platform
)

spot_enable_warnings(spot_ui)
