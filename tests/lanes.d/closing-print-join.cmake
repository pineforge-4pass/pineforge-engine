list(APPEND TEST_SOURCES test_close_print_priced_fills)
pineforge_add_unit_test(test_close_print_priced_fills)

if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_all_call_size test_pooc_close_rank)
    pineforge_add_unit_test(test_close_all_call_size)
    pineforge_add_unit_test(test_pooc_close_rank)
endif()
