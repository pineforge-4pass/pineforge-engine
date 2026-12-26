list(APPEND TEST_SOURCES test_two_digests test_two_digests_one_by_one)
pineforge_add_unit_test(test_two_digests)
pineforge_add_unit_test(test_two_digests_one_by_one)
add_test(NAME test_two_digests_hashlib
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_two_digests.py
        $<TARGET_FILE:test_two_digests> $<TARGET_FILE:test_two_digests_one_by_one>)
