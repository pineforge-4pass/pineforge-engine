if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_quarters_of_the_months_on_file)
    pineforge_add_unit_test(test_quarters_of_the_months_on_file)
endif()
