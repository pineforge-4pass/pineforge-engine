if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_after_margin_follow_up_at_close)
    pineforge_add_unit_test(test_close_after_margin_follow_up_at_close)
endif()
