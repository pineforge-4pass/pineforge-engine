// TradingView's callback and lifecycle tapes as ONE strategy module
// (tests/fixtures/callback_lifecycle, test_callback_lifecycle_tapes).
//
// Every tape keeps the frozen generated strategy codegen emitted for it
// (generated.cpp). Built one module per tape, each module linked its own copy
// of the library; here they share one translation unit and one copy:
// tests/CMakeLists.txt writes callback_lifecycle_tapes.inc, which places
// each tape's generated.cpp in a namespace of its own and prefixes its C entry
// points (strategy_create becomes callback_lifecycle_<tape>__strategy_create, and so on), so
// the test binds one tape's entry points by prefix. The headers the generated
// files include are included here first; their #pragma once makes the
// includes inside the namespaces no-ops.

#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>
#if __has_include(<pineforge/checked_settings.hpp>)
#include <pineforge/checked_settings.hpp>
#endif
#include <pineforge/math.hpp>
#include <pineforge/series.hpp>
#include <pineforge/na.hpp>
#include <pineforge/color.hpp>
#include <pineforge/log.hpp>
#include <pineforge/str_utils.hpp>
#include <pineforge/session_time.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "callback_lifecycle_tapes.inc"
