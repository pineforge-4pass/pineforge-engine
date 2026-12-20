if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_native_call_fill_event)
    pineforge_add_unit_test(test_native_call_fill_event)
endif()
