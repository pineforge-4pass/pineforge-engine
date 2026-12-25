if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_weeks_beside_a_file_stamped_otherwise)
    pineforge_add_unit_test(test_own_weeks_beside_a_file_stamped_otherwise)
endif()
