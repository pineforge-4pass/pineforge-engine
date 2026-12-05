# The N-day request.security partition is generated, not stored.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_multi_day_periods_bounded)
    pineforge_add_unit_test(test_multi_day_periods_bounded)
    # About 530 s alone and 689 s in a parallel run: start it first. It keeps
    # no time limit.
    set_tests_properties(test_multi_day_periods_bounded PROPERTIES COST 600)
    add_test(NAME test_multi_day_periods_bounded_limits
        COMMAND ${Python3_EXECUTABLE} -B
            ${PROJECT_SOURCE_DIR}/scripts/check_ctest_limits.py
            --ctest ${CMAKE_CTEST_COMMAND}
            --test-dir ${CMAKE_CURRENT_BINARY_DIR}
            --test test_multi_day_periods_bounded
            --min-cost 600)
endif()
