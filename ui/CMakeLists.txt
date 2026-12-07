add_library(spot_ui STATIC
    src/strings.cpp
    src/launcher_view_model.cpp
)

target_include_directories(spot_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(spot_ui
    PUBLIC spot_services
    PRIVATE spot_platform
)

spot_enable_warnings(spot_ui)
