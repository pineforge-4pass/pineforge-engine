if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_kept_hours_last_through_a_run)
    pineforge_add_unit_test(test_kept_hours_last_through_a_run)
endif()
