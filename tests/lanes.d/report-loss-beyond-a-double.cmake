if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_report_loss_beyond_a_double)
    pineforge_add_unit_test(test_report_loss_beyond_a_double)
endif()
