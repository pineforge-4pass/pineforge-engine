// TradingView's calc_on_order_fills competing-order tapes as ONE strategy
// module (tests/fixtures/coof_competing_tick, test_coof_competing_tick_tapes).
//
// Every tape keeps the frozen generated strategy codegen emitted for it
// (generated.cpp). They share one translation unit and one copy of the
// library: tests/CMakeLists.txt writes coof_competing_tick_tapes.inc, which
// places each tape's generated.cpp in a namespace of its own and prefixes its C
// entry points (strategy_create becomes coof_competing_tick_<tape>__
// strategy_create, and so on), so the test binds one tape's entry points by
// prefix. converted_programs.hpp has what the generated files need outside of
// their namespaces. Test code only: nothing here is part of the library.

#include "converted_programs.hpp"

#include "coof_competing_tick_tapes.inc"
