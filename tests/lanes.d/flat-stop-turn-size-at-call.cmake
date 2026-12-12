if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_flat_stop_turn_size_at_call)
    pineforge_add_unit_test(test_flat_stop_turn_size_at_call)
endif()
