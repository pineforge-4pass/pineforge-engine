if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_stop_turn_sized_at_call)
    pineforge_add_unit_test(test_stop_turn_sized_at_call)
endif()
