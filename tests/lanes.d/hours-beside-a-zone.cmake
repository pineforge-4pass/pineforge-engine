if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_hours_beside_a_zone)
    pineforge_add_unit_test(test_hours_beside_a_zone)
endif()
