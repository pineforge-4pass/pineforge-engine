# The searches are counted in place of the library's own function, by its Linux name.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_report_number_work)
    pineforge_add_unit_test(test_report_number_work)
endif()
