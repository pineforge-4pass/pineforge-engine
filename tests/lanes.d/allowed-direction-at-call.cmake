if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_allowed_direction_at_call)
    pineforge_add_unit_test(test_allowed_direction_at_call)
endif()
