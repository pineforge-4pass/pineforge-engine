if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_hours_loans)
    pineforge_add_unit_test(test_listed_hours_loans)
endif()
