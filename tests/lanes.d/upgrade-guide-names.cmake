if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_upgrade_guide_names)
    pineforge_add_unit_test(test_upgrade_guide_names)
endif()
