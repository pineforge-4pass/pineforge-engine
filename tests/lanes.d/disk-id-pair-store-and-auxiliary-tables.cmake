# Auxiliary disk tables.
if(UNIX)
    list(APPEND TEST_SOURCES test_id_pair_store)
    pineforge_add_unit_test(test_id_pair_store)
endif()
