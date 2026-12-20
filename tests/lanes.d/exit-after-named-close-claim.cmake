if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_after_named_close_claim)
    pineforge_add_unit_test(test_exit_after_named_close_claim)
endif()
