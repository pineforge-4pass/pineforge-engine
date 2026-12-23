if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_and_month_words)
    pineforge_add_unit_test(test_day_and_month_words)
endif()
