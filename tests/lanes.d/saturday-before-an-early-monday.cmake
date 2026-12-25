if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_saturday_before_an_early_monday)
    pineforge_add_unit_test(test_saturday_before_an_early_monday)
endif()
