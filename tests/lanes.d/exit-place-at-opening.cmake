if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_place_at_opening)
    pineforge_add_unit_test(test_exit_place_at_opening)
endif()
