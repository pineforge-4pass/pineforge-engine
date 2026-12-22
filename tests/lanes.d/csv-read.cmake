add_test(NAME test_run_strategy_csv_read_stdlib
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_run_strategy_csv_read.py" stdlib)
if(_pf_numpy_import STREQUAL "0")
    add_test(NAME test_run_strategy_csv_read_numpy
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_run_strategy_csv_read.py" numpy)
endif()
