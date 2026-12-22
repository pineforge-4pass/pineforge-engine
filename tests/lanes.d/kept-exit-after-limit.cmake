if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_kept_exit_after_limit)
    pineforge_add_unit_test(test_kept_exit_after_limit)
endif()
