if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cancel_all_empty_reset)
    pineforge_add_unit_test(test_cancel_all_empty_reset)
endif()
