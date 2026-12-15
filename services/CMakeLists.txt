find_package(yyjson CONFIG REQUIRED)

add_library(spot_services STATIC
    src/search_coordinator.cpp
    src/configuration_manager.cpp
    src/app_discovery.cpp
    src/file_index_service.cpp
    src/windows_search_source.cpp
    src/openai_provider.cpp
    src/ai_service.cpp
    src/llama_sidecar.cpp
    src/llm_json.cpp
    src/llm_transport.cpp
    src/llm_format.cpp
    src/llm_provider_catalog.cpp
    src/llm_provider.cpp
    src/semantic_search.cpp
    src/vector_index.cpp
    src/content_extractor.cpp
    src/embedding_search.cpp
    src/search_fusion.cpp
    src/web_search.cpp
    src/plugin_host.cpp
    src/update_service.cpp
)

# 头文件不编译，仅登记进 target 供 IDE 归属（含尚未被引用的接口）
target_sources(spot_services PRIVATE
    include/spot/services/search_coordinator.h
    include/spot/services/configuration_manager.h
    include/spot/services/app_discovery.h
    include/spot/services/ai_provider.h
    include/spot/services/ai_service.h
    include/spot/services/openai_provider.h
    include/spot/services/llama_sidecar.h
    include/spot/services/llm_json.h
    include/spot/services/llm_transport.h
    include/spot/services/llm_format.h
    include/spot/services/llm_provider_catalog.h
    include/spot/services/llm_provider.h
    include/spot/services/semantic_search.h
    include/spot/services/vector_index.h
    include/spot/services/content_extractor.h
    include/spot/services/embedding_search.h
    include/spot/services/search_fusion.h
    include/spot/services/web_search.h
    include/spot/services/plugin_host.h
    include/spot/services/plugin_worker_protocol.h
    include/spot/services/index_coordinator.h
    include/spot/services/file_index_service.h
    include/spot/services/windows_search_source.h
    include/spot/services/update_service.h
)

target_include_directories(spot_services PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(spot_services PRIVATE ${CMAKE_SOURCE_DIR}/plugins/sdk/include)

target_link_libraries(spot_services
    PUBLIC spot_core_cpp
    PRIVATE spot_platform yyjson::yyjson
)

spot_enable_warnings(spot_services)
