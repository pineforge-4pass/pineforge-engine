if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_add_then_close_all_on_close)
    pineforge_add_unit_test(test_add_then_close_all_on_close)
endif()
