if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_note_renewal)
    pineforge_add_unit_test(test_note_renewal NO_DEFAULT_ROW ROWS
        test_note_renewal_names names
        test_note_renewal_same same)
endif()
