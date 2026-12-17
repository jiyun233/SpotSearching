find_package(GTest CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)

# Test executables share one DLL directory; serialize link/post-build copies.
set_property(GLOBAL APPEND PROPERTY JOB_POOLS spot_test_link=1)

add_executable(spot_bench_files EXCLUDE_FROM_ALL bench_file_index.cpp)
target_link_libraries(spot_bench_files PRIVATE spot_core_cpp)
spot_enable_warnings(spot_bench_files)
spot_copy_runtime_dlls(spot_bench_files)
set_property(TARGET spot_bench_files PROPERTY JOB_POOL_LINK spot_test_link)

add_executable(spot_tests_core
    core/test_matcher.cpp
    core/test_scorer.cpp
    core/test_result_list.cpp
    core/test_engine.cpp
    core/test_query_cache.cpp
    core/test_config.cpp
    core/test_index.cpp
    core/test_file_index.cpp
    core/test_thread_pool.cpp
    core/test_history.cpp
)

target_link_libraries(spot_tests_core PRIVATE spot_core_cpp unofficial::sqlite3::sqlite3 GTest::gtest_main)
spot_enable_warnings(spot_tests_core)
set_property(TARGET spot_tests_core PROPERTY JOB_POOL_LINK spot_test_link)
spot_copy_runtime_dlls(spot_tests_core)

include(GoogleTest)
gtest_discover_tests(spot_tests_core)

if(WIN32)
    function(spot_add_test_plugin target source)
        add_library(${target} MODULE ${source})
        target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/plugins/sdk/include)
        target_compile_definitions(${target} PRIVATE SPOT_PLUGIN_BUILD_DLL UNICODE _UNICODE)
        set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
            PREFIX ""
        )
        spot_enable_warnings(${target})
    endfunction()

    spot_add_test_plugin(test_plugin_bad_abi plugins/test_plugin_bad_abi.c)
    spot_add_test_plugin(test_plugin_crash plugins/test_plugin_crash.c)
    spot_add_test_plugin(test_plugin_no_capability plugins/test_plugin_no_capability.c)

    add_executable(spot_tests_services
        services/test_search_coordinator.cpp
        services/test_configuration_manager.cpp
        services/test_app_discovery.cpp
        services/test_file_catalog.cpp
        services/test_file_preview.cpp
        services/test_shell_events.cpp
        services/test_file_index_service.cpp
        services/test_privileged_index.cpp
        services/test_windows_search.cpp
        services/test_deep_search.cpp
        services/test_ai_provider.cpp
        services/test_llm_semantic.cpp
        services/test_f25_embedding.cpp
        services/test_f26_web_search.cpp
        services/test_f28_update.cpp
        services/test_plugin_host.cpp
        ui/test_launcher_view_model.cpp
    )

    add_dependencies(spot_tests_services spot_plugin_hello spot_plugin_demo_calculator spot_plugin_worker
                     test_plugin_bad_abi test_plugin_crash test_plugin_no_capability)
    target_link_libraries(spot_tests_services PRIVATE spot_ui spot_services spot_platform GTest::gtest_main)
    target_compile_definitions(spot_tests_services PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
        SPOT_TEST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/plugins"
    )
    spot_enable_warnings(spot_tests_services)
    set_property(TARGET spot_tests_services PROPERTY JOB_POOL_LINK spot_test_link)
    spot_copy_runtime_dlls(spot_tests_services)
    gtest_discover_tests(spot_tests_services)
endif()
