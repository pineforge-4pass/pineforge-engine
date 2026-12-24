if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_day_opens_behind_its_stamp)
    pineforge_add_unit_test(test_made_day_opens_behind_its_stamp)
endif()
