# Preflight collects the run_json_misc and converter modules under docker/.
add_test(NAME test_s4e_run_failure_code_numbers
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_s4e_run_failure_code_numbers"
        ${PROJECT_SOURCE_DIR}/tests/test_run_failure_code_numbers.py)
add_test(NAME test_s4e_ci_guard_gaps
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_s4e_ci_guard_gaps"
        ${PROJECT_SOURCE_DIR}/tests/test_s4e_ci_guard_gaps.py)
add_test(NAME test_s4e_misc_contracts
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_s4e_misc_contracts"
        ${PROJECT_SOURCE_DIR}/tests/test_s4e_misc_contracts.py)
if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_exit_scratch_scope_teardown_fault)
    pineforge_add_unit_test(test_exit_scratch_scope_teardown_fault)
endif()
