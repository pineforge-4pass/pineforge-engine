# What a script reads of a trading day comes from the list of trading days.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_script_reads_the_list_of_days)
    pineforge_add_unit_test(test_script_reads_the_list_of_days)
endif()
