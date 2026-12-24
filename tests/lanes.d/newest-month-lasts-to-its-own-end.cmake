if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_newest_month_lasts_to_its_own_end)
    pineforge_add_unit_test(test_newest_month_lasts_to_its_own_end)
endif()
