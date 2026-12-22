if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_second_cancel_takes_next
         test_exit_id_takeover_after_fill test_exit_fee_per_lot_under_any
         test_report_largest_with_only_open_trades)
    pineforge_add_unit_test(test_exit_second_cancel_takes_next)
    pineforge_add_unit_test(test_exit_id_takeover_after_fill)
    pineforge_add_unit_test(test_exit_fee_per_lot_under_any)
    pineforge_add_unit_test(test_report_largest_with_only_open_trades)
endif()
