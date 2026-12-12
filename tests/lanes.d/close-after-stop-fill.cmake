if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_after_stop_fill)
    pineforge_add_unit_test(test_close_after_stop_fill)
endif()
