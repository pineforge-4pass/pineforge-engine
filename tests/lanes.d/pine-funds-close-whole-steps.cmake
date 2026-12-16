if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pine_funds_close_whole_steps)
    pineforge_add_unit_test(test_pine_funds_close_whole_steps)
endif()
