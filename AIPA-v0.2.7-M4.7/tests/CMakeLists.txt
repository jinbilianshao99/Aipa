add_executable(aipa_tests
    test_main.cpp
)

target_link_libraries(aipa_tests PRIVATE AIPA::Core)
target_compile_features(aipa_tests PRIVATE cxx_std_20)

if(AIPA_BUILD_TESTS AND (NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_CXX_FLAGS MATCHES "-fsanitize"))
    target_compile_definitions(aipa_tests PRIVATE AIPA_BUILD_TESTING=1)
endif()

if(AIPA_ENABLE_WARNINGS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(aipa_tests PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

add_test(NAME aipa_tests COMMAND aipa_tests)
add_test(NAME recovery_after_journal COMMAND aipa_tests --fault-point=after_journal)
add_test(NAME recovery_after_backup COMMAND aipa_tests --fault-point=after_backup)
add_test(NAME recovery_after_first_commit COMMAND aipa_tests --fault-point=after_first_commit)
add_test(NAME recovery_before_commit_marker COMMAND aipa_tests --fault-point=before_commit_marker)
add_test(NAME recovery_external_modification
    COMMAND aipa_tests --fault-point=after_first_commit --externally-modify-target)

add_test(NAME aipa_exchange_cli
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/cli_exchange_test.sh $<TARGET_FILE:aipa>
)
set_tests_properties(aipa_exchange_cli PROPERTIES TIMEOUT 60)

add_test(NAME aipa_chat_cli
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/cli_chat_test.sh $<TARGET_FILE:aipa>
)
set_tests_properties(aipa_chat_cli PROPERTIES TIMEOUT 60)
add_test(NAME aipa_fs_cli
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/cli_fs_test.sh $<TARGET_FILE:aipa>
)
set_tests_properties(aipa_fs_cli PROPERTIES TIMEOUT 60)
