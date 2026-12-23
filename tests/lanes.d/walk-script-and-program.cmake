if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_walk_script_and_program)
    pineforge_add_unit_test(test_walk_script_and_program)
endif()
