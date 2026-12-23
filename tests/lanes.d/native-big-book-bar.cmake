# What a bar on which nothing happens reads back of a large book. Source-free, so
# the row also runs in the kernel-only profile.
list(APPEND TEST_SOURCES test_native_big_book_bar)
pineforge_add_unit_test(test_native_big_book_bar)
