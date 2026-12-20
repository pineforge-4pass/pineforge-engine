if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_restored_public_cases)
    pineforge_add_unit_test(test_restored_public_cases)
endif()
