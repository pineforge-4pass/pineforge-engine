if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cohort_for_live_limit_new_id)
    pineforge_add_unit_test(test_cohort_for_live_limit_new_id)
endif()
