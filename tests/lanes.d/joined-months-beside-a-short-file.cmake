if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_months_beside_a_short_file)
    pineforge_add_unit_test(test_joined_months_beside_a_short_file)
endif()
