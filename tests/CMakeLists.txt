find_package(GTest CONFIG REQUIRED)

add_executable(spot_tests_core
    core/test_matcher.cpp
    core/test_scorer.cpp
    core/test_result_list.cpp
    core/test_engine.cpp
    core/test_query_cache.cpp
    core/test_config.cpp
    core/test_index.cpp
    core/test_thread_pool.cpp
)

target_link_libraries(spot_tests_core PRIVATE spot_core GTest::gtest_main)
spot_enable_warnings(spot_tests_core)
spot_copy_runtime_dlls(spot_tests_core)

include(GoogleTest)
gtest_discover_tests(spot_tests_core)

if(WIN32)
    add_executable(spot_tests_services
        services/test_search_coordinator.cpp
        services/test_configuration_manager.cpp
        services/test_app_discovery.cpp
        ui/test_launcher_view_model.cpp
    )

    target_link_libraries(spot_tests_services PRIVATE spot_ui spot_services GTest::gtest_main)
    spot_enable_warnings(spot_tests_services)
    spot_copy_runtime_dlls(spot_tests_services)
    gtest_discover_tests(spot_tests_services)
endif()
