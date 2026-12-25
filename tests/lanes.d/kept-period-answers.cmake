if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_kept_period_answers)
    pineforge_add_unit_test(test_kept_period_answers)
endif()
