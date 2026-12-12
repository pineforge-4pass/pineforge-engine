if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_call_check_held_lots)
    pineforge_add_unit_test(test_call_check_held_lots)
endif()
