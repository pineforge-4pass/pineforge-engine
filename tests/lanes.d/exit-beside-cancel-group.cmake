if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_beside_cancel_group)
    pineforge_add_unit_test(test_exit_beside_cancel_group)
endif()
