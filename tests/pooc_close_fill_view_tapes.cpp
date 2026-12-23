// TradingView's POOC same-pass position-view tapes as ONE strategy module
// (tests/fixtures/pooc_close_fill_view, test_pooc_close_fill_view_tapes).
//
// Every tape keeps the frozen generated strategy codegen emitted for it
// (generated.cpp). They share one translation unit and one copy of the
// library: tests/CMakeLists.txt writes pooc_close_fill_view_tapes.inc, which
// places each tape's generated.cpp in a namespace of its own and prefixes its
// C entry points (strategy_create becomes
// pooc_close_fill_view_<tape>__strategy_create, and so on), so the test binds
// one tape's entry points by prefix. converted_programs.hpp has what the
// generated files need outside of their namespaces.

#include "converted_programs.hpp"

#include "pooc_close_fill_view_tapes.inc"
