if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_print_that_does_not_come)
    pineforge_add_unit_test(test_live_print_that_does_not_come)
endif()
