# It reads the sources and the pages, and runs nothing.
add_test(NAME test_hints_ask_for_all_days_off
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_hints_ask_for_all_days_off.py)
