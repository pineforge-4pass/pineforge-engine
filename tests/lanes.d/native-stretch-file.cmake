# A report file can't tell whether the bars of its run went by together.
if(UNIX)
    list(APPEND TEST_SOURCES test_native_stretch_file)
    pineforge_add_unit_test(test_native_stretch_file)
endif()
