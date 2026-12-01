if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_placement_payload_coverage)
    pineforge_add_unit_test(test_placement_payload_coverage)
endif()
