if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_fifo_exit_fee_share)
    pineforge_add_unit_test(test_fifo_exit_fee_share)
endif()
