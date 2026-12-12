add_test(NAME test_lanes_cmake_d_controls COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/scripts/test_check_lanes_cmake_d.py)
set_tests_properties(test_lanes_cmake_d_controls PROPERTIES LABELS slow)
