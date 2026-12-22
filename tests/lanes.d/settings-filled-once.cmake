if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_settings_filled_once)
    pineforge_add_unit_test(test_settings_filled_once)
endif()
