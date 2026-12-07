if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_fill_reentry_same_bar)
    pineforge_add_unit_test(test_fill_reentry_same_bar)
endif()
