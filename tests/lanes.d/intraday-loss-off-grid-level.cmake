if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_intraday_loss_off_grid_level)
    pineforge_add_unit_test(test_intraday_loss_off_grid_level)
endif()
