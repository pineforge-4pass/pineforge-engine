if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_turn_before_held_stop)
    pineforge_add_unit_test(test_turn_before_held_stop)
endif()
