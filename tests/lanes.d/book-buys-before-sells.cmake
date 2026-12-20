if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_book_buys_before_sells)
    pineforge_add_unit_test(test_book_buys_before_sells)
endif()
