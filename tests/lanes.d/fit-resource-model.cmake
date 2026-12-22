add_test(NAME test_fit_resource_model COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_fit_resource_model.py)
set_tests_properties(test_fit_resource_model PROPERTIES LABELS "resource-model")
