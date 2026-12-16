if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_daily_loss_fill_sequence)
    pineforge_add_unit_test(test_daily_loss_fill_sequence)
endif()
