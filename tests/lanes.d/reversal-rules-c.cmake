# The fenced block builds this table and registers only its individual rows.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reversal_rules_c)
endif()
