if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_short_day_every_kind)
    pineforge_add_unit_test(test_short_day_every_kind)
endif()
