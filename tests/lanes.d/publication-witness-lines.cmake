# The witness's measuring mode prints a line in full. It reads no private file.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_publication_witness_lines)
    pineforge_add_unit_test(test_publication_witness_lines)
endif()
