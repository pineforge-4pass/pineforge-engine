# The test drives the Pine host, so it exists only where the Pine layer is built.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_signed_percent_fee)
    pineforge_add_unit_test(test_signed_percent_fee)
endif()
