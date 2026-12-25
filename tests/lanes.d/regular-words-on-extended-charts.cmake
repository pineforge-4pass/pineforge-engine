if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_regular_words_on_extended_charts)
    pineforge_add_unit_test(test_regular_words_on_extended_charts)
endif()
