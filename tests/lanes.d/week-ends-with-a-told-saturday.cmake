if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_ends_with_a_told_saturday)
    pineforge_add_unit_test(test_week_ends_with_a_told_saturday)
endif()
