if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_day_on_file_lasts_to_its_close)
    pineforge_add_unit_test(test_last_day_on_file_lasts_to_its_close)
endif()
