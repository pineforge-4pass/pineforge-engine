if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_intraday_loss_after_cover)
    pineforge_add_unit_test(test_intraday_loss_after_cover)
endif()
