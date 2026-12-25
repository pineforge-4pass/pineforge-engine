if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_date_with_a_late_bar_alone)
    pineforge_add_unit_test(test_date_with_a_late_bar_alone)
endif()
