if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_unlisted_short_day_by_class)
    pineforge_add_unit_test(test_unlisted_short_day_by_class)
endif()
