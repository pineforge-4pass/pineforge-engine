# A same-id call that replaces a waiting order ends that order in the run
# journal at the call, both when the journal keeps the order's acceptance in its
# external pages and when it has already retired it under the default window.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_replace_cancel_nonresident)
    pineforge_add_unit_test(test_replace_cancel_nonresident)
endif()
