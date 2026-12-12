if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_turn_counted_steps)
    pineforge_add_unit_test(test_turn_counted_steps)
endif()
