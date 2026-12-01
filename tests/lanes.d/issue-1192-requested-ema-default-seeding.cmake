if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1192_requested_ema_default_seeding)
    pineforge_add_unit_test(test_issue_1192_requested_ema_default_seeding)
endif()
