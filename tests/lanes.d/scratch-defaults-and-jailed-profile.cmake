# One substantive test per file; no duration limits.
list(APPEND TEST_SOURCES test_scratch_defaults)
pineforge_add_unit_test(test_scratch_defaults)
add_test(NAME test_run_json_jailed_profile
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_jailed_profile"
        ${PROJECT_SOURCE_DIR}/tests/test_run_json_jailed_profile.py)
add_test(NAME test_scratch_tables_docs
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_scratch_tables_docs"
        ${PROJECT_SOURCE_DIR}/tests/test_scratch_tables_docs.py)
