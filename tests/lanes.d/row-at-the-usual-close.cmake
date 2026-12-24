if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_row_at_the_usual_close)
    pineforge_add_unit_test(test_row_at_the_usual_close)
endif()
