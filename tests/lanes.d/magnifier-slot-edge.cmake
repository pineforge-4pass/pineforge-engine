if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_magnifier_slot_edge)
    pineforge_add_unit_test(test_magnifier_slot_edge)
endif()
