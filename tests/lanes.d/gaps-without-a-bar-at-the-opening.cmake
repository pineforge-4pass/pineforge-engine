if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_gaps_without_a_bar_at_the_opening)
    pineforge_add_unit_test(test_gaps_without_a_bar_at_the_opening)
endif()
