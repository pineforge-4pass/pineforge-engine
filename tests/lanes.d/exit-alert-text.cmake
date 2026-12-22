if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_alert_text)
    pineforge_add_unit_test(test_exit_alert_text)
endif()
