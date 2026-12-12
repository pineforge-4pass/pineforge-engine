if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_same_id_recall)
    pineforge_add_unit_test(test_entry_same_id_recall)
endif()
