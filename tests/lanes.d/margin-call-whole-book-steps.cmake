if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_margin_call_whole_book_steps)
    pineforge_add_unit_test(test_margin_call_whole_book_steps)
endif()
