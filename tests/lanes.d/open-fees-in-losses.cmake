if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_open_fees_in_losses)
    pineforge_add_unit_test(test_open_fees_in_losses)
endif()
