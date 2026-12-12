if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_exact_recall_queue_place)
    pineforge_add_unit_test(test_entry_exact_recall_queue_place)
endif()
