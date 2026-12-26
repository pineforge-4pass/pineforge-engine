if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_entries_like_one)
    pineforge_add_unit_test(test_several_entries_like_one)
endif()
