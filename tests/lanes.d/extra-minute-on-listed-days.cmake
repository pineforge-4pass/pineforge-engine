if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_extra_minute_on_listed_days)
    pineforge_add_unit_test(test_extra_minute_on_listed_days)
endif()
