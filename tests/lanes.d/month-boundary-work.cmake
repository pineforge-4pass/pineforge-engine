if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_month_boundary_work)
    pineforge_add_unit_test(test_month_boundary_work)
endif()
