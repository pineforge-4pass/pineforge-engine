// TradingView's callback and lifecycle tapes as ONE strategy module
// (tests/fixtures/callback_lifecycle, test_callback_lifecycle_tapes).
//
// Every tape keeps the frozen generated strategy codegen emitted for it
// (generated.cpp). Built one module per tape, each module linked its own copy
// of the library; here they share one translation unit and one copy:
// tests/CMakeLists.txt writes callback_lifecycle_tapes.inc, which places
// each tape's generated.cpp in a namespace of its own and prefixes its C entry
// points (strategy_create becomes callback_lifecycle_<tape>__strategy_create, and so on), so
// the test binds one tape's entry points by prefix. converted_programs.hpp has
// what the generated files need outside of their namespaces.

#include "converted_programs.hpp"

#include "callback_lifecycle_tapes.inc"
