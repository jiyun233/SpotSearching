function(spot_add_example_plugin target source)
    add_library(${target} MODULE ${source})
    target_include_directories(${target} PRIVATE sdk/include)
    target_compile_definitions(${target} PRIVATE SPOT_PLUGIN_BUILD_DLL UNICODE _UNICODE)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
        PREFIX ""
    )
    spot_enable_warnings(${target})
endfunction()

spot_add_example_plugin(spot_plugin_hello examples/hello-source/hello_source.c)
spot_add_example_plugin(spot_plugin_demo_calculator examples/demo-calculator/demo_calculator.c)

# 独立插件工作进程：与宿主同目录（或 SPOT_PLUGIN_WORKER 指定），负责加载并执行单个插件 DLL。
add_executable(spot_plugin_worker worker/plugin_worker_main.cpp)
target_include_directories(spot_plugin_worker PRIVATE
    sdk/include
    ${CMAKE_SOURCE_DIR}/services/include
)
target_compile_definitions(spot_plugin_worker PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
spot_enable_warnings(spot_plugin_worker)
