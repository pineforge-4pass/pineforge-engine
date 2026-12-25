# Inputs that only make the script's bar longer go into it together, and nobody can tell.
list(APPEND TEST_SOURCES test_native_inputs_together)
pineforge_add_unit_test(test_native_inputs_together)
