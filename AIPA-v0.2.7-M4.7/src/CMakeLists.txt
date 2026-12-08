add_library(aipa_core
    core/error.cpp
    cli/exchange_terminal_io.cpp
    application/scan_service.cpp
    project/project_config.cpp
    project/project_root.cpp
    index/hash.cpp
    index/project_index_store.cpp
    scanner/scanner.cpp
    context/markdown_exporter.cpp
    context/context_builder.cpp
    application/context_service.cpp
    application/conversation_journal.cpp
    application/task_state_store.cpp
    application/task_plan_store.cpp
    application/exchange_service.cpp
    application/read_service.cpp
    application/patch_service.cpp
    protocol/json_value.cpp
    protocol/markdown_extractor.cpp
    protocol/request_parser.cpp
    protocol/patch_request_parser.cpp
    protocol/task_plan_request.cpp
    protocol/request_validator.cpp
    reader/safe_file_reader.cpp
    response/response_builder.cpp
    response/response_store.cpp
    exchange/exchange_workspace.cpp
    performance/bounded_executor.cpp
)

add_library(AIPA::Core ALIAS aipa_core)

target_include_directories(aipa_core
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(aipa_core PUBLIC cxx_std_20)
target_link_libraries(aipa_core PUBLIC Threads::Threads)

if(AIPA_TEST_FAULTS)
    target_compile_definitions(aipa_core PRIVATE AIPA_BUILD_TESTING=1)
endif()

add_executable(aipa main.cpp cli/executor_command.cpp)
target_link_libraries(aipa PRIVATE AIPA::Core)
if(AIPA_STATIC_EXECUTABLE)
    target_link_options(aipa PRIVATE -static)
endif()

if(AIPA_ENABLE_WARNINGS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(target aipa_core aipa)
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Wconversion -Wshadow
        )
    endforeach()
endif()

# GCC 14/16 can emit a false-positive -Wmaybe-uninitialized from libstdc++
# std::variant move internals for JsonValue wrapped in Result<JsonValue>.
# Keep the strict warnings enabled for the rest of the project; suppress only
# this diagnostic for the JSON parser translation unit.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set_source_files_properties(protocol/json_value.cpp PROPERTIES
        COMPILE_OPTIONS "-Wno-maybe-uninitialized"
    )
endif()
