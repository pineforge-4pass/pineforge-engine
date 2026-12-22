if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_limit_close_keeps_size)
    pineforge_add_unit_test(test_limit_close_keeps_size)
endif()
