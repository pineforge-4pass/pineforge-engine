# Its row for the levels of waiting orders needs a debug library and stands in tests/CMakeLists.txt,
# with the linker's option for the letters.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_visited_price_work)
    pineforge_add_unit_test(test_visited_price_work NO_DEFAULT_ROW ROWS
        test_numbers_taken_apart_once step
        test_fee_without_letters fee
        test_lots_added_up_once_a_price lots)
endif()
