#pragma once

// What a translation unit needs before it takes several converted programs (a
// fixture's generated.cpp), each into a namespace of its own: the tape modules
// (tests/*_tapes.cpp) and tests/run_failure_codes_strategies.hpp. The function
// pineforge_add_frame_program in tests/CMakeLists.txt writes the namespaces and
// renames the programs' C functions; it stops the configure step when a program
// needs something that isn't here.

// Every header that a converted program includes. Included here first, its
// #pragma once makes the program's own line inside the namespace a no-op.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/save_ta.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/color.hpp>
#include <pineforge/generic_matrix.hpp>
#include <pineforge/log.hpp>
#include <pineforge/math.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/save/matrix.hpp>
#include <pineforge/save/strategy.hpp>
#include <pineforge/save/ta.hpp>
#include <pineforge/series.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/str_utils.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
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

// A converted program calls these helpers by their global name (::_pf_on_step),
// so that no name of a script can take their place. Inside a namespace its own
// ones aren't global any more: these are, once for all programs of the file.
// The text is the converter's: ROUND_STEPS_CPP, pineforge_codegen/codegen/tables.py.
#include "converted_program_rounding.inc"
