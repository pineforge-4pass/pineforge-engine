if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_words_of_a_session)
    pineforge_add_unit_test(test_words_of_a_session)
endif()
