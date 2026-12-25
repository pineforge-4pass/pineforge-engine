if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_weeks_stamped_on_a_saturday)
    pineforge_add_unit_test(test_own_weeks_stamped_on_a_saturday)
endif()
