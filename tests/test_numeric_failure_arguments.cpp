#include <pineforge/drawing.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/str_utils.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/timeframe.hpp>

#include "../src/source/pine_run_failure.hpp"

#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace pineforge;
using Code = RunFailureCode;
int failures = 0;

void expect_value(const RunFailureValue& value, Code code, std::string_view args) {
    if (value.code == code && value.args && std::string_view(*value.args) == args) return;
    std::cerr << "Expected " << run_failure_code_name(code) << ' ' << args
              << ", got " << run_failure_code_name(value.code) << ' '
              << (value.args ? *value.args : "{}") << '\n';
    ++failures;
}

template<class Error, class Raise>
void expect_failure(Code code, std::string_view args, std::string_view text, Raise raise) {
    try {
        raise();
    } catch (const Error& error) {
        expect_value(classify_run_failure(error), code, args);
        if (text != std::string_view(error.what())) {
            std::cerr << "Expected " << text << ", got " << error.what() << '\n';
            ++failures;
        }
        return;
    }
    std::cerr << "Missing failure: " << text << '\n';
    ++failures;
}
} // namespace

int main() {
    // The public arguments are names, also where the raising site passes a number.
    expect_failure<std::invalid_argument>(Code::pine_invalid_argument,
        R"({"argument":"type","function":"ta.pivot_point_levels","rule":"unknown_option"})",
        "pivot point levels: unknown type ''", [] { (void)ta::pivot_levels_type(""); });
    expect_failure<std::runtime_error>(Code::pine_invalid_argument,
        R"({"argument":"developing","function":"ta.pivot_point_levels","rule":"unsupported_combination"})",
        "pivot point levels: the Woodie type has no developing levels (a Woodie "
        "period's levels need the open of the period after it)", [] {
            ta::PivotPointLevels levels;
            levels.compute(ta::PivotLevelsType::Woodie, true, true, 1, 2, 0, 1);
        });

    DrawingArena<LineRec> lines;
    const auto line = pf_line_new(lines, 0, 1, 1000, 2, XLoc::bar_time);
    expect_failure<pine_drawing_error>(Code::pine_invalid_argument,
        R"({"argument":"xloc","function":"line.get_price","rule":"requires_xloc_bar_index"})",
        "line.get_price requires xloc.bar_index", [&] { pf_line_get_price(lines, line, 1); });
    expect_failure<pine_drawing_error>(Code::pine_na_reference, R"({"object":"line"})",
        "drawing access on na handle", [&] { pf_line_get_x1(lines, Line{}); });

    constexpr auto map_args = R"({"bar_index":7,"code":"RE10070","currSize":3,"maxSize":3})";
    const MapCapacityError map_error(3, 3, 7);
    expect_failure<MapCapacityError>(Code::pine_map_capacity_exceeded, map_args,
        "Error on bar 7: A map cannot have more than 3 key-value pairs. The current size is 3.",
        [&] { throw map_error; });
    expect_value(source::numeric_failure(map_error), Code::pine_map_capacity_exceeded, map_args);

    constexpr auto timeframe_args = R"({"argument":"timeframe","rule":"unparseable"})";
    expect_failure<std::out_of_range>(Code::pine_invalid_argument, timeframe_args,
        "timeframe multiplier out of int range", [] { tf_multiplier("2147483648D"); });
    expect_failure<std::out_of_range>(Code::pine_invalid_argument, timeframe_args,
        "timeframe '40000000': seconds out of int range", [] { tf_to_seconds("40000000"); });

    // The calendar rejects a space in a zone before looking up a zone file.
    constexpr auto zone_args = R"({"bar_index":-1,"function":"format_time","zone":"bad zone"})";
    expect_failure<std::runtime_error>(Code::pine_timezone_error, zone_args,
        "Error before the first bar: Incorrect `timezone` value for the format_time() "
        "function: \"bad zone\". The value must be a string in either UTC/GMT notation "
        "(e.g. \"UTC-5\", \"GMT+0530\") or an IANA time zone database name "
        "(e.g. \"America/New_York\").", [] { str_format_time(0, "yyyy", "bad zone"); });
    expect_value(source::numeric_failure(Code::pine_timezone_error,
        {{"function", "format_time"}, {"bar_index", -1}, {"zone", "bad zone"}}),
        Code::pine_timezone_error, zone_args);

    const auto named = validate_run_failure_name("pine_timezone_error",
        {{"function", DiagnosticCode::clock_format}, {"bar_index", -1}, {"zone", "bad zone"}});
    if (named.status != RunFailureValidationStatus::accepted || !named.value) {
        std::cerr << "Expected a registered timezone function\n";
        ++failures;
    } else {
        expect_value(*named.value, Code::pine_timezone_error, zone_args);
    }
    if (make_run_failure(Code::pine_na_reference, {{"object", DiagnosticCode::clock_format}}).code
        != Code::engine_invariant) {
        std::cerr << "Accepted a timezone function as an object\n";
        ++failures;
    }
    return failures ? 1 : 0;
}
