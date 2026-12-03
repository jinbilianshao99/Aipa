cmake_minimum_required(VERSION 3.20)

set(AIPA_PROJECT_VERSION 0.2.7)

project(AIPA
    VERSION ${AIPA_PROJECT_VERSION}
    DESCRIPTION "AI Project Assistant - local project context and file operation tool"
    LANGUAGES CXX
)

option(AIPA_BUILD_TESTS "Build AIPA unit tests" ON)
option(AIPA_BUILD_BENCHMARKS "Build reproducible AIPA performance benchmarks" OFF)
option(AIPA_ENABLE_WARNINGS "Enable strict compiler warnings" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "AIPA v0.2.x currently supports Linux only.")
endif()

find_package(Threads REQUIRED)

include(GNUInstallDirs)

add_subdirectory(src)

if(AIPA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(AIPA_BUILD_BENCHMARKS)
    add_executable(aipa_benchmark benchmarks/aipa_benchmark.cpp)
    target_link_libraries(aipa_benchmark PRIVATE AIPA::Core)
    if(AIPA_ENABLE_WARNINGS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(aipa_benchmark PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
    endif()
endif()

install(TARGETS aipa RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
