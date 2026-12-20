if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_book_call_order)
    pineforge_add_unit_test(test_book_call_order)
endif()
