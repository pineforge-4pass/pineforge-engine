if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_saturdays_row_shows_its_own_bar)
    pineforge_add_unit_test(test_saturdays_row_shows_its_own_bar)
endif()
