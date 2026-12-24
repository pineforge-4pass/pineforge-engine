if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_new_month_behind_a_monday_off)
    pineforge_add_unit_test(test_new_month_behind_a_monday_off)
endif()
