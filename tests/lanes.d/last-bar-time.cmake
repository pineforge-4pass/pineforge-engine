if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_bar_time)
    pineforge_add_unit_test(test_last_bar_time)
endif()
