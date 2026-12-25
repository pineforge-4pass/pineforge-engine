if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_on_file_beside_untold_dates)
    pineforge_add_unit_test(test_days_on_file_beside_untold_dates)
endif()
