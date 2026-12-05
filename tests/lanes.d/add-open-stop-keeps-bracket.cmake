if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_add_open_stop_keeps_bracket)
    pineforge_add_unit_test(test_add_open_stop_keeps_bracket)
endif()
