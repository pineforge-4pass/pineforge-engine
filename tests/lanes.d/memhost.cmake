list(APPEND TEST_SOURCES test_memhost)
pineforge_add_unit_test(test_memhost)
# Its compile definitions are in the memhost fence in tests/CMakeLists.txt.
set_tests_properties(test_memhost PROPERTIES LABELS "mem;LAB-DISKSCRATCH")
