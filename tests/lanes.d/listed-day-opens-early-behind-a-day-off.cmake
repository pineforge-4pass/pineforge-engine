if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_day_opens_early_behind_a_day_off)
    pineforge_add_unit_test(test_listed_day_opens_early_behind_a_day_off)
endif()
