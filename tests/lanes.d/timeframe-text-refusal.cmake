if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_timeframe_text_refusal)
    pineforge_add_unit_test(test_timeframe_text_refusal)
endif()
