if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_text_hours_periods)
    pineforge_add_unit_test(test_text_hours_periods)
endif()
