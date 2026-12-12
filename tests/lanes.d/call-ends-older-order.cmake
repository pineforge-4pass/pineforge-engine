if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_call_ends_older_order)
    pineforge_add_unit_test(test_call_ends_older_order)
endif()
