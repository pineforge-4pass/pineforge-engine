if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_night_written_behind_its_day)
    pineforge_add_unit_test(test_night_written_behind_its_day)
endif()
