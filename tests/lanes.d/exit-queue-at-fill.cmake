if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_queue_at_fill)
    pineforge_add_unit_test(test_exit_queue_at_fill)
endif()
