if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_intraday_loss_synth_fill_point)
    pineforge_add_unit_test(test_intraday_loss_synth_fill_point)
    add_test(NAME test_intraday_loss_synth_fill_point_issue_1253
             COMMAND test_intraday_loss_synth_fill_point i1253)
endif()
