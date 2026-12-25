if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_night_closes_alike_on_any_evening)
    pineforge_add_unit_test(test_night_closes_alike_on_any_evening)
endif()
