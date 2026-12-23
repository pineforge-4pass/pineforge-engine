// TradingView's per-entry exit tapes as ONE strategy module
// (tests/fixtures/per_entry_exit, test_per_entry_exit_tapes).
//
// Every tape keeps the frozen generated strategy codegen emitted for it
// (generated.cpp). They share one translation unit and one copy of the
// library: tests/CMakeLists.txt writes per_entry_exit_tapes.inc, which places
// each tape's generated.cpp in a namespace of its own and prefixes its C entry
// points (strategy_create becomes per_entry_exit_<tape>__strategy_create, and
// so on), so the test binds one tape's entry points by prefix.
// converted_programs.hpp has what the generated files need outside of their
// namespaces.

#include "converted_programs.hpp"

#include "per_entry_exit_tapes.inc"
