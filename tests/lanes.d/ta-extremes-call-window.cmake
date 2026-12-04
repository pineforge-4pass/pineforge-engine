if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_ta_extremes_call_window)
    pineforge_add_unit_test(test_ta_extremes_call_window)
endif()
