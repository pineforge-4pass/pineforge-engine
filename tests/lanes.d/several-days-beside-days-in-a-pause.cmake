if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_beside_days_in_a_pause)
    pineforge_add_unit_test(test_several_days_beside_days_in_a_pause)
endif()
