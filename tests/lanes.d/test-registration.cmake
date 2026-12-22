# Every test source is run by a build profile, or is listed with its reason.
add_test(NAME test_registration_coverage
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/scripts/check_test_registration.py)
add_test(NAME test_registration_coverage_controls
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/scripts/test_check_test_registration.py)
