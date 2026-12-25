if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_days_cut_inside_a_session)
    pineforge_add_unit_test(test_own_days_cut_inside_a_session)
endif()
