if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_call_keeps_collected_exits)
    pineforge_add_unit_test(test_call_keeps_collected_exits)
endif()
