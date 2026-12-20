# Pinned private rows (tests/private_fixture_rows.txt) that the private overlay
# registers through its own tests/lanes.d files. Without the overlay each row is
# registered here as the pinned SKIP placeholder, so the fixture-less run keeps
# the row and skips it; with the overlay the source is present and only the
# overlay's registration exists, so no row is registered twice.
if(NOT test_issue_1142_week_on_daily_final IN_LIST _pf_kernel_absent_rows AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test_issue_1142_week_on_daily_final.cpp")
    add_test(NAME test_issue_1142_week_on_daily_final COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/test_issue_1142_week_on_daily_final.cpp")
    set_tests_properties(test_issue_1142_week_on_daily_final PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
endif()

if(NOT test_native_match_hash_witness IN_LIST _pf_kernel_absent_rows AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test_native_match_hash_witness.cpp")
    add_test(NAME test_native_match_hash_witness COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/test_native_match_hash_witness.cpp")
    set_tests_properties(test_native_match_hash_witness PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
endif()

if(NOT test_order_link_book IN_LIST _pf_kernel_absent_rows AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test_order_link_book.cpp")
    add_test(NAME test_order_link_book COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/test_order_link_book.cpp")
    set_tests_properties(test_order_link_book PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
endif()

if(NOT test_order_machine IN_LIST _pf_kernel_absent_rows AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test_order_machine.cpp")
    add_test(NAME test_order_machine COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/test_order_machine.cpp")
    set_tests_properties(test_order_machine PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
endif()

if(NOT test_session_day_edge_flags IN_LIST _pf_kernel_absent_rows AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test_session_day_edge_flags.cpp")
    add_test(NAME test_session_day_edge_flags COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/test_session_day_edge_flags.cpp")
    set_tests_properties(test_session_day_edge_flags PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
endif()
