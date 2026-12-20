if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_cover_relations)
    pineforge_add_unit_test(test_exit_cover_relations)
endif()
