cmake_minimum_required(VERSION 3.20)

set(AIPA_PROJECT_VERSION 0.3.0)

project(AIPA
    VERSION ${AIPA_PROJECT_VERSION}
    DESCRIPTION "AI Project Assistant - local project context and file operation tool"
    LANGUAGES CXX
)

option(AIPA_BUILD_TESTS "Build AIPA unit tests" ON)
option(AIPA_BUILD_BENCHMARKS "Build reproducible AIPA performance benchmarks" OFF)
option(AIPA_STATIC_EXECUTABLE "Build a standalone Linux and WSL executable" OFF)
option(AIPA_ENABLE_WARNINGS "Enable strict compiler warnings" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "AIPA targets Linux. On Windows, configure and build inside a WSL 2 distribution.")
endif()

find_package(Threads REQUIRED)

include(GNUInstallDirs)

set(AIPA_TEST_FAULTS OFF)
if(AIPA_BUILD_TESTS AND (NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_CXX_FLAGS MATCHES "-fsanitize"))
    set(AIPA_TEST_FAULTS ON)
endif()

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
install(FILES README.md RELEASE.md CHANGELOG.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(DIRECTORY docs/ DESTINATION ${CMAKE_INSTALL_DOCDIR}/docs
    FILES_MATCHING PATTERN "*.md")

set(CPACK_GENERATOR "TGZ")
set(CPACK_PACKAGE_FILE_NAME "aipa-${PROJECT_VERSION}-linux-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_PACKAGE_CHECKSUM "SHA256")
include(CPack)
