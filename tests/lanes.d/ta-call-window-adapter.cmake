if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_ta_call_window_adapter)
    pineforge_add_unit_test(test_ta_call_window_adapter)
endif()
