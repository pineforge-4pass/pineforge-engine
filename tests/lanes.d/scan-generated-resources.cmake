add_test(NAME test_scan_generated_resources COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_scan_generated_resources.py)
set_tests_properties(test_scan_generated_resources PROPERTIES LABELS "resource-model")
