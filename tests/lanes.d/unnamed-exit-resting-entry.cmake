if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_unnamed_exit_resting_entry)
    pineforge_add_unit_test(test_unnamed_exit_resting_entry)
endif()
