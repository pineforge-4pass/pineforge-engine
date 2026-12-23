# Indicators at a call site that skips bars: the kernel's, then the source layer's,
# then the close one bar back as the engine hands it to them.
list(APPEND TEST_SOURCES test_ta_call_clocks)
pineforge_add_unit_test(test_ta_call_clocks)
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pine_ta_call_clocks test_previous_bar_close)
    pineforge_add_unit_test(test_pine_ta_call_clocks)
    pineforge_add_unit_test(test_previous_bar_close)
endif()
