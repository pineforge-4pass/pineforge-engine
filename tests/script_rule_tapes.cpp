// TradingView's explicit-quantity and close-time bar-fill tapes as ONE strategy
// module (tests/fixtures/explicit_qty_floor, tests/fixtures/pooc_close_bar_fills,
// test_script_rule_tapes).
//
// Every tape keeps the frozen generated strategy codegen emitted for its
// strategy.pine (generated.cpp), so the test runs the product path: the
// generated code, the library and scripts/run_strategy.py's configuration.
// tests/CMakeLists.txt writes script_rule_tapes.inc, which places each tape's
// generated.cpp in a namespace of its own and prefixes its C entry points
// (strategy_create becomes script_rule_<root>_<tape>__strategy_create, and so
// on), so the test binds one tape's entry points by prefix.
// converted_programs.hpp has what the generated files need outside of their
// namespaces.

#include "converted_programs.hpp"

#include "script_rule_tapes.inc"
