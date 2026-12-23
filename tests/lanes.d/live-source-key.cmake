# An order is replaced only by a call with the same id.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_source_key_identity)
    pineforge_add_unit_test(test_live_source_key_identity)
    list(APPEND TEST_SOURCES test_live_source_key_spellings)
    pineforge_add_unit_test(test_live_source_key_spellings)
endif()
