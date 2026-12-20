if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_machine_margin_terms)
    pineforge_add_unit_test(test_machine_margin_terms)
endif()
