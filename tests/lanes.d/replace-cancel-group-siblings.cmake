# A call that replaces a member of a cancel group ends the group's other
# waiting members in the run journal, in the calculation of that call.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_replace_cancel_group_siblings)
    pineforge_add_unit_test(test_replace_cancel_group_siblings)
endif()
