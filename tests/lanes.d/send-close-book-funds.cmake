if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_send_close_book_funds)
    pineforge_add_unit_test(test_send_close_book_funds)
endif()
