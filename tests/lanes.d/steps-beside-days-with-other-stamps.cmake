if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_steps_beside_days_with_other_stamps)
    pineforge_add_unit_test(test_steps_beside_days_with_other_stamps)
endif()
