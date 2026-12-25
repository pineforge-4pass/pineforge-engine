# The walks are counted by the pages they give back, which the engine doesn't do on ARM.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    list(APPEND TEST_SOURCES test_report_list_walks)
    pineforge_add_unit_test(test_report_list_walks)
endif()
