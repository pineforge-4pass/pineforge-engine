if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_steps_ahead_from_a_saturday)
    pineforge_add_unit_test(test_steps_ahead_from_a_saturday)
endif()
