list(APPEND TEST_SOURCES test_memstop2)
pineforge_add_unit_test(test_memstop2)
# Its compile definition is in the memstop2 fence in tests/CMakeLists.txt.
set_tests_properties(test_memstop2 PROPERTIES LABELS "mem;LAB-DISKSCRATCH")
