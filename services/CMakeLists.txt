add_library(spot_services STATIC
    src/search_coordinator.cpp
    src/configuration_manager.cpp
)

target_include_directories(spot_services PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(spot_services
    PUBLIC spot_core_cpp
    PRIVATE spot_platform
)

spot_enable_warnings(spot_services)
