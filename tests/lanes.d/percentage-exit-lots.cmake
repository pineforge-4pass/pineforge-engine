if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_percentage_exit_lots)
    pineforge_add_unit_test(test_percentage_exit_lots)
endif()
