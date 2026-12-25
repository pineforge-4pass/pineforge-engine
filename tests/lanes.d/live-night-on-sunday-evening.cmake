if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_night_on_sunday_evening)
    pineforge_add_unit_test(test_live_night_on_sunday_evening)
endif()
