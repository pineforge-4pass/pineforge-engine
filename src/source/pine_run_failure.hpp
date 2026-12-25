#pragma once

// The run-failure code the Pine adapter's spec refusal carries (run_failure.hpp).
// Not installed API.

#include <pineforge/native_run_spec.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/map_capacity.hpp>

namespace pineforge::source {

// Keep the message handed to the C++ exception independent of the
// structured fields sent to the diagnostic renderer.
inline RunFailureValue numeric_failure(RunFailureCode failure, const RunFailureArgs& args) {
    return make_numeric_run_failure(failure, args);
}

inline RunFailureValue numeric_failure(const MapCapacityError& error) {
    return error.numeric_failure();
}

// The code PineExecutionAdapter::project throws "Pine adapter produced invalid
// native run spec field N" with, chosen by the refused field:
//   symbol facts (5-14, 16-18)                -> symbol_metadata_rejected{field}
//   the quantity grid (22)                    -> lot_grid_rejected
//   the strategy's own settings (15, 19-21, 23, 25-28, 39-40, 43-60, 65)
//                                             -> strategy_settings_rejected{field}
//   the run options (3, 4, 29-33, 37)         -> run_options_rejected{option}
//   the installed symbol feeds (66-71)        -> symbol_feeds_refused
//                                                {kernel_refused_series, field}
//   every field the adapter builds itself     -> engine_invariant
// The argument is the field's name in snake_case, never its number.
RunFailureValue run_spec_field_failure(NativeRunSpecField field) noexcept;

// The refusal project() throws for that field (src/source/pine_adapter.cpp).
[[noreturn]] void refuse_run_spec_field(NativeRunSpecField field);

// Why hours with dates or weekdays are refused, with what to write instead: the first part
// that can't be read, as it is written, or no hours behind the last date. Empty for any others.
std::string refused_entry(const std::string& hours, const std::string& timezone);
// The same for the hours of a single date (session_corrections). Empty for hours that can be read.
std::string refused_date_hours(std::int32_t date, const std::string& hours);

// The symbol_feeds_refused `field` of an installed symbol feed's spec field
// (66-71), or nullptr for any other field.
const char* instrument_feed_field_name(NativeRunSpecField field) noexcept;

// Throws setting_rejected for the name of a setting that an earlier version
// took, with the text that says what to do instead. Any other name passes.
void refuse_old_setting(const std::string& name);

}  // namespace pineforge::source
