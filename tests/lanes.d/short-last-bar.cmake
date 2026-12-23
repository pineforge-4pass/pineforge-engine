if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_short_last_bar)
    pineforge_add_unit_test(test_short_last_bar)
endif()
