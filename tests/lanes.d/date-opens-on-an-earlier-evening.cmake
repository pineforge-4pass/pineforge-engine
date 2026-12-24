if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_date_opens_on_an_earlier_evening)
    pineforge_add_unit_test(test_date_opens_on_an_earlier_evening)
endif()
