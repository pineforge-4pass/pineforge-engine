// Stable run-failure codes (include/pineforge/run_failure.hpp) through real
// generated strategies and the C ABI.
//
// Each row runs a strategy codegen emitted (tests/fixtures/run_failure_codes,
// compiled into this binary by run_failure_codes_strategies.hpp) through the C
// entry points a harness calls, and asserts four things a consumer reads after
// a run: the code (strategy_get_last_error_code), its arguments as canonical JSON
// (strategy_get_last_error_args), the English (strategy_get_last_error) and the
// run status (strategy_last_run_status), plus the report's trade count. The
// English, the status and the trade count are the ones the base engine
// (7a1f01c0, before run-failure codes existed) reported for the same run: the
// codes ride beside the text and change nothing else.
//
// Native hosts (no Pine source layer) then drive the kernel's own bar preflight
// and the callback catch sites that wrote no text before. Without a run: every
// generated-code helper, the field -> code table of the adapter's run-spec
// refusal for every NativeRunSpecField, and the registry against
// docker/run_failure_codes.json.

#include "run_failure_codes_strategies.hpp"

#include <pineforge/checked_settings.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_module.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/runtime_context.hpp>

#include "../src/source/pine_run_failure.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifndef PINEFORGE_RUN_FAILURE_CATALOG
#error "PINEFORGE_RUN_FAILURE_CATALOG must name docker/run_failure_codes.json"
#endif

namespace {

using pineforge::RunFailureArg;
using pineforge::RunFailureArgs;
using pineforge::RunFailureClass;
using pineforge::RunFailureCode;
using pineforge::RunFailureValue;

int g_checks = 0;
int g_failures = 0;

std::string json_quote(const std::string& text) {
    std::string out = "\"";
    for (const unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20 || c == 0x7F) {
            char buffer[8];
            std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(c));
            out += buffer;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

void check(bool ok, const std::string& what, int line) {
    ++g_checks;
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
}

void check_eq(const std::string& got, const std::string& want, const std::string& what,
              int line) {
    ++g_checks;
    if (got == want) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL line %d: %s\n  got:  %s\n  want: %s\n", line, what.c_str(),
                 json_quote(got).c_str(), json_quote(want).c_str());
}

#define CHECK(cond) check((cond), #cond, __LINE__)
#define CHECK_EQ(what, got, want) check_eq((got), (want), (what), __LINE__)

std::string code_name(RunFailureCode code) { return pineforge::run_failure_code_name(code); }

// A value's arguments as the C getter spells them: "{}" when there are none.
std::string args_json(const RunFailureValue& value) {
    return value.args ? *value.args : std::string("{}");
}

// ---------------------------------------------------------------------------
// Strategy rows.

struct Observed {
    std::string text, code, args;
    bool text_null = false, code_null = false, args_null = false;
    int status = -9;
    int trades = -1;
};

struct Expected {
    const char* code;
    const char* args;
    // strategy_get_last_error: byte for byte what base 7a1f01c0 printed for the
    // same run, except the native-host rows that name new English (base
    // printed "" there: a silent failure).
    const char* text;
    int status;  // strategy_last_run_status, as base reported it unless the row says so
    int trades;  // Completed runs count all closes, including any range-end close.
                 // Other rows keep the base count (-1: no report).
};

Observed observe(void* s) {
    Observed o;
    const char* text = strategy_get_last_error(s);
    const char* code = strategy_get_last_error_code(s);
    const char* args = strategy_get_last_error_args(s);
    o.text_null = text == nullptr;
    o.code_null = code == nullptr;
    o.args_null = args == nullptr;
    o.text = text ? text : "";
    o.code = code ? code : "";
    o.args = args ? args : "";
    o.status = strategy_last_run_status(s);
    return o;
}

// One handle of one generated strategy, freed at scope exit.
struct Handle {
    const rfc::Strategy& strategy;
    void* s;
    explicit Handle(const rfc::Strategy& which) : strategy(which), s(which.create(nullptr)) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (s) strategy.free(s);
    }
    void input(const char* name, const char* value) const { strategy.set_input(s, name, value); }
    Observed run(std::vector<pineforge::Bar> bars, const char* input_tf,
                 const char* script_tf) const {
        pineforge::ReportC report{};
        strategy.run_full(s, bars.data(), static_cast<int>(bars.size()), input_tf, script_tf, 0, 4,
                          PF_MAGNIFIER_ENDPOINTS, &report);
        Observed o = observe(s);
        o.trades = report.total_trades;
        strategy.report_free(&report);
        return o;
    }
};

void expect_row(const char* row, const Observed& got, const Expected& want) {
    std::printf("row %-38s code=%s args=%s status=%d trades=%d text=%s\n", row, got.code.c_str(),
                got.args.c_str(), got.status, got.trades, json_quote(got.text).c_str());
    const std::string at = std::string(row) + ": ";
    // A live handle never answers NULL.
    CHECK(!got.text_null && !got.code_null && !got.args_null);
    CHECK_EQ(at + "code", got.code, want.code);
    CHECK_EQ(at + "args", got.args, want.args);
    CHECK_EQ(at + "English", got.text, want.text);
    CHECK_EQ(at + "run status (base 7a1f01c0)", std::to_string(got.status),
             std::to_string(want.status));
    if (want.trades >= 0) {
        CHECK_EQ(at + "report trades (base 7a1f01c0)", std::to_string(got.trades),
                 std::to_string(want.trades));
    }
}

const char* const kNoDataTail = ": no data is pinned for this request, and its value was read";

std::string stop_text(const std::string& call, int line) {
    return call + " at line " + std::to_string(line) + kNoDataTail;
}

// runtime.error carrying the English of every forgeable class
// still reads strategy_runtime_error, whatever it says -- the empty message
// included, whose text is "" while the code says a run failed.
void forged_runtime_error_rows(const std::vector<pineforge::Bar>& minute) {
    const std::string no_data_shape =
        stop_text(R"(request.security("BINANCE:ETHUSDT", "60", ...))", 3);
    const struct {
        const char* row;
        const char* forged_case;
        std::string text;
    } rows[] = {
        {"forged_native_prefix", "1", "native x"},
        {"forged_bad_alloc", "2", "std::bad_alloc"},
        {"forged_no_data_stop", "3", no_data_shape},
        {"forged_symbol_feeds", "4", "--symbol-feeds: x"},
        {"forged_spec_field_13", "5", "Pine adapter produced invalid native run spec field 13"},
        {"forged_empty_message", "6", ""},
    };
    for (const auto& row : rows) {
        Handle h(rfc::kForged);
        h.input("Case", row.forged_case);
        expect_row(row.row, h.run(minute, "1", "1"),
                   {"strategy_runtime_error", "{}", row.text.c_str(), 1, 1});
    }
}

// recalc_cap. The first-open loop guard of pine_scheduler_native.cpp
// ("Pine COOF first-open loop guard exhausted") needs more than 1 << 20 market
// orders accepted in ONE first-open recalculation, and accepting and executing
// them costs quadratic time (10,000 took 24.5 s): no script reaches it. A
// calc_on_order_fills strategy that reverses on every fill advances along the
// bar's path and completes; the kernel's own recalculation cap only skips.
void calc_on_order_fills_rows(const std::vector<pineforge::Bar>& minute) {
    Handle h(rfc::kCoof);
    expect_row("coof_runaway_completes", h.run(minute, "1", "1"), {"", "", "", 0, 236});
    // The guard's exception as its site throws it: still a std::overflow_error
    // with the same text, read as recalc_cap.
    try {
        throw pineforge::coded<std::overflow_error>(RunFailureCode::recalc_cap, {},
                                                    "Pine COOF first-open loop guard exhausted");
    } catch (const std::overflow_error& error) {
        const RunFailureValue value = pineforge::classify_run_failure(error);
        CHECK_EQ("recalc_cap site: code", code_name(value.code), "recalc_cap");
        CHECK_EQ("recalc_cap site: args", args_json(value), "{}");
        CHECK_EQ("recalc_cap site: what()", error.what(),
                 "Pine COOF first-open loop guard exhausted");
    }
}

// A syminfo session the run spec cannot parse (field 13)
// and a duplicate chart timestamp are refused before the run begins (status
// 0); after the duplicate, a valid run on the same handle clears the record.
void refused_begin_rows(const std::vector<pineforge::Bar>& minute) {
    {
        Handle h(rfc::kForged);
        h.input("Case", "0");
        strategy_set_syminfo_session(h.s, "bogus");
        const auto got = h.run(minute, "1", "1");
        CHECK(got.text.find("session") != std::string::npos);
        expect_row("spec_field_13_unparseable_session", got,
                   {"symbol_metadata_rejected", R"({"field":"session"})",
                    "Pine adapter produced invalid native run spec field session", 0, 0});
    }
    // The hours of "regular" and "extended" are refused as the session is.
    for (const char* key : {"regular_hours", "extended_hours"}) {
        Handle h(rfc::kForged);
        h.input("Case", "0");
        CHECK(strategy_set_syminfo_string(h.s, key, "bogus") == 0);
        expect_row(key, h.run(minute, "1", "1"),
                   {"symbol_metadata_rejected", R"({"field":"session"})",
                    "Pine adapter produced invalid native run spec field session", 0, 0});
    }
    // Hours with dates or weekdays are refused where one part has a typing error, whichever it is, and where none trade
    // behind the last date. The text names the part as it was written and says what to write instead.
    const std::string with_date = "' can't be read. Write a date and its hours as in 20251128/0930-1300, and no hours "
                                  "behind the slash where nothing trades";
    const struct {
        const char *name, *hours;
        std::string why;
    } dated[]{
        {"_ends", "0930-1600:23456#20300105/", "nothing trades from the last date on. Leave the last date out of the "
                                               "hours, or write hours for it"},
        {"_first_part", "0930-16oo#20300105/0930-1300#20300108/0930-1600",
         "the part '0930-16oo' can't be read. Write hours as in 0930-1600"},
        {"_middle_part", "0930-1600#20300105/0930-13oo#20300108/0930-1600", "the part '20300105/0930-13oo" + with_date},
        {"_last_part", "0930-1600#20300105/0930-1300#20300108/0930-16oo", "the part '20300108/0930-16oo" + with_date},
        {"_no_such_date", "0930-1600#20300230/0930-1300#20300401/0930-1600",
         "the part '20300230/0930-1300" + with_date},
        {"_weekday", "0930-1600:2345|0930-13oo:6",
         "the part '0930-13oo:6' can't be read. Write hours as in 0930-1600"}};
    for (const std::string key : {"session", "regular_hours", "extended_hours"})
        for (const auto& row : dated) {
            Handle h(rfc::kForged);
            h.input("Case", "0");
            if (key == "session") strategy_set_syminfo_session(h.s, row.hours);
            else CHECK(strategy_set_syminfo_string(h.s, key.c_str(), row.hours) == 0);
            const auto text = std::string("invalid session '") + row.hours + "': " + row.why;
            expect_row((key + row.name).c_str(), h.run(minute, "1", "1"),
                       {"symbol_metadata_rejected", R"({"field":"session"})", text.c_str(), 0, 0});
        }
    // So are the hours of a single date. The text names the date.
    {
        Handle h(rfc::kForged);
        h.input("Case", "0");
        CHECK(strategy_add_syminfo_session_correction(h.s, 20300104, "0930-1300") == 0);
        CHECK(strategy_add_syminfo_session_correction(h.s, 20300107, "0930-13oo") == 0);
        expect_row("hours_of_a_single_date", h.run(minute, "1", "1"),
                   {"symbol_metadata_rejected", R"({"field":"session_corrections"})",
                    "invalid session_corrections: the hours '0930-13oo' of 20300107 can't be read. Write hours as in "
                    "0930-1300", 0, 0});
    }
    {
        // Field 22 (QuantityGrid, lot_grid_rejected) has no C ABI road: the
        // setter keeps only a finite positive qty_step and drops the rest, so
        // the projected spec never carries a grid the validator refuses. The
        // field's code is pinned by run_spec_field_rows below.
        Handle h(rfc::kForged);
        h.input("Case", "0");
        strategy_set_syminfo_metadata(h.s, "qty_step", -1.0);
        // derived from rule 18c: no qty_step is declared, so each entry size keeps its first six digits (252-b-sixdigits); no margin call follows, so the run makes 29 closed trades and one open at the end.
        expect_row("bad_qty_step_dropped_not_refused", h.run(minute, "1", "1"),
                   {"", "", "", 0, 30});
    }
    {
        Handle h(rfc::kForged);
        h.input("Case", "0");
        expect_row("duplicate_chart_timestamp", h.run(rfc::make_bars(60, 60000, 5), "1", "1"),
                   {"chart_bars_rejected",
                    R"({"field":"timestamp","index":5,"reason":"not_increasing"})",
                    "bar[5].timestamp must be strictly increasing", 0, 0});
        // The next successful run on the same handle clears the record.
        // derived from rule 18c: no qty_step is declared, so each entry size keeps its first six digits (252-b-sixdigits); no margin call follows, so the run makes 29 closed trades and one open at the end.
        expect_row("success_after_coded_failure", h.run(minute, "1", "1"), {"", "", "", 0, 30});
    }
    {
        // One handle: the session refusal, then a script whose runtime.error
        // prints that refusal's English. The second run reads
        // strategy_runtime_error, never the earlier record's code.
        Handle h(rfc::kForged);
        h.input("Case", "0");
        strategy_set_syminfo_session(h.s, "bogus");
        expect_row("same_handle_session_refusal", h.run(minute, "1", "1"),
                   {"symbol_metadata_rejected", R"({"field":"session"})",
                    "Pine adapter produced invalid native run spec field session", 0, 0});
        strategy_set_syminfo_session(h.s, "24x7");
        h.input("Case", "5");
        expect_row("same_handle_forged_refusal_text", h.run(minute, "1", "1"),
                   {"strategy_runtime_error", "{}",
                    "Pine adapter produced invalid native run spec field 13", 1, -1});
    }
}

// An array of bars longer than the chart's own. TradingView refuses it too.
class CoarserArray final : public rfc_finer::GeneratedStrategy {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, "60", input_tf_);
    }
};

// A request.security_lower_tf coarser than the chart, refused while the
// script is prepared: the lifecycle completes (status 0, an empty report), and
// the text and the code say the run failed while the status does not.
void preparation_rows(const std::vector<pineforge::Bar>& five) {
    {
        // expectation corrected: finer_than_input -> lower_tf_not_finer_than_script, because a
        // value finer than the input is no failure any more: it reads na.
        auto coarser = rfc::kFiner;
        coarser.create = [](const char*) -> void* {
            return static_cast<rfc_finer::GeneratedStrategy*>(new CoarserArray());
        };
        Handle h(coarser);
        expect_row("preparation_failure_completes", h.run(five, "5", "5"),
                   {"request_timeframe_unsupported",
                    R"({"reason":"lower_tf_not_finer_than_script","script_tf":"5"})",
                    "request.security_lower_tf: requested timeframe '60' must be finer than script "
                    "timeframe '5'. The timeframe must not be longer than the chart's.",
                    0, 0});
    }
}

// The first column establishes the rows. An out-of-range column still
// carries the matrix call site's code rather than the logic_error fallback.
void matrix_rows(const std::vector<pineforge::Bar>& minute) {
    Handle h(rfc::kMatrix);
    // TradingView accepts [1] as the first column of an empty matrix on the first bar (reading rz2m15)
    // derived from rule 18c: no qty_step is declared, so each entry size keeps its first six digits (252-b-sixdigits); no margin call follows, so the run makes 29 closed trades and one open at the end.
    expect_row("matrix_add_col_empty", h.run(minute, "1", "1"), {"", "", "", 0, 30});
    auto matrix = pineforge::PineGenericMatrix<int>::new_(0, 0, 0);
    matrix.add_col(0, std::vector<int>{1});
    try {
        matrix.add_col(2, std::vector<int>{2});
        CHECK(false);
    } catch (const std::out_of_range& error) {
        const RunFailureValue value = pineforge::classify_run_failure(error);
        CHECK_EQ("matrix.add_col: still a std::logic_error, code", code_name(value.code),
                 "pine_matrix_error");
        CHECK_EQ("matrix.add_col: args", args_json(value),
                 R"({"function":"matrix.add_col","reason":"column_index_out_of_range"})");
        CHECK_EQ("matrix.add_col: what()", error.what(),
                 "matrix.add_col: column index out of range");
    }
}

// The generated no-data and other-symbol stops, hand-edited into
// the helpers (fixtures/run_failure_codes/helper_stops/provenance.json), carry
// their call spelling, function and line; a function outside the helper's
// closed list cannot mint a code.
void helper_stop_rows(const std::vector<pineforge::Bar>& minute) {
    const std::string us_eq_a = R"(request.financial("NASDAQ:US_EQ_A", "TOTAL_REVENUE", ...))";
    const std::string eth = R"(request.security("BINANCE:ETHUSDT", "60", ...))";
    const std::string sol =
        R"(request.security(input.symbol("BINANCE:SOLUSDT", "Other") at line 6, "60", ...))";
    const std::string msft = R"(request.financial("NASDAQ:MSFT", "TOTAL_REVENUE", ...))";
    const struct {
        const char* row;
        const char* stop_case;
        const char* code;
        std::string args;
        std::string text;
    } rows[] = {
        {"helper_no_data_request", "1", "no_data_request",
         R"js({"call":"request.financial(\"NASDAQ:US_EQ_A\", \"TOTAL_REVENUE\", ...)",)js"
         R"js("function":"request.financial","line":4})js",
         stop_text(us_eq_a, 4)},
        {"helper_other_symbol_literal", "2", "other_symbol_request",
         R"js({"call":"request.security(\"BINANCE:ETHUSDT\", \"60\", ...)",)js"
         R"js("function":"request.security","line":5,"symbol":"BINANCE:ETHUSDT"})js",
         stop_text(eth, 5)},
        {"helper_other_symbol_computed", "3", "other_symbol_request",
         R"js({"call":"request.security(input.symbol(\"BINANCE:SOLUSDT\", \"Other\") at line 6, )js"
         R"js(\"60\", ...)","function":"request.security","line":6})js",
         stop_text(sol, 6)},
        {"helper_function_outside_list", "4", "engine_invariant", "{}", stop_text(msft, 7)},
    };
    for (const auto& row : rows) {
        Handle h(rfc::kHelpers);
        h.input("Case", row.stop_case);
        expect_row(row.row, h.run(minute, "1", "1"),
                   {row.code, row.args.c_str(), row.text.c_str(), 1, 1});
    }
}

// Every generated-code helper of run_failure.hpp, raised directly: the same
// std::runtime_error with the English as what(), the helper's own code with
// its arguments, and engine_invariant for any value outside a closed list.
void helper_contract_rows() {
    struct Row {
        const char* row;
        std::function<void()> raise;
        const char* code;
        const char* args;
    };
    using namespace pineforge;
    const Row rows[] = {
        {"pine_runtime_error", [] { pine_runtime_error("E"); }, "strategy_runtime_error", "{}"},
        {"pine_no_data_stop", [] { pine_no_data_stop("request.earnings", "c(\"x\")", 9, "E"); },
         "no_data_request", R"js({"call":"c(\"x\")","function":"request.earnings","line":9})js"},
        {"pine_no_data_stop outside list",
         [] { pine_no_data_stop("request.security", "c", 9, "E"); }, "engine_invariant", "{}"},
        // Canonical escaping: quote and backslash escaped, control bytes as
        // six-character escapes, a byte that is not well-formed UTF-8 as
        // U+FFFD, the rest kept.
        {"pine_no_data_stop escaping",
         [] { pine_no_data_stop("request.earnings", "q\"\\\x01\x7f\xc3(\xe2\x82\xac", 9, "E"); },
         "no_data_request",
         "{\"call\":\"q\\\"\\\\\\u0001\\u007f\xEF\xBF\xBD(\xE2\x82\xAC\",\"function\":"
         "\"request.earnings\",\"line\":9}"},
        {"pine_other_symbol_stop symbol",
         [] { pine_other_symbol_stop("request.security_lower_tf", "NYSE:IBM", "c", 3, "E"); },
         "other_symbol_request",
         R"({"call":"c","function":"request.security_lower_tf","line":3,"symbol":"NYSE:IBM"})"},
        {"pine_other_symbol_stop no symbol",
         [] { pine_other_symbol_stop("request.security", nullptr, "c", 3, "E"); },
         "other_symbol_request", R"({"call":"c","function":"request.security","line":3})"},
        {"pine_other_symbol_stop outside list",
         [] { pine_other_symbol_stop("request.financial", nullptr, "c", 3, "E"); },
         "engine_invariant", "{}"},
        {"pine_array_stop method",
         [] { pine_array_stop("index_out_of_bounds", "get", "E"); }, "pine_array_error",
         R"({"method":"get","reason":"index_out_of_bounds"})"},
        {"pine_array_stop no method", [] { pine_array_stop("empty_array_access", nullptr, "E"); },
         "pine_array_error", R"({"reason":"empty_array_access"})"},
        {"pine_array_stop outside list", [] { pine_array_stop("off_by_one", "get", "E"); },
         "engine_invariant", "{}"},
        {"pine_collection_stop na", [] { pine_collection_stop("matrix", "na_reference", "E"); },
         "pine_na_reference", R"({"object":"matrix"})"},
        {"pine_collection_stop historical",
         [] { pine_collection_stop("array", "historical_modified", "E"); }, "pine_array_error",
         R"({"collection":"array","reason":"historical_modified"})"},
        {"pine_collection_stop outside list",
         [] { pine_collection_stop("map", "historical_modified", "E"); }, "engine_invariant",
         "{}"},
        {"pine_collection_stop na outside list",
         [] { pine_collection_stop("map", "na_reference", "E"); }, "engine_invariant", "{}"},
        {"pine_collection_stop unknown reason",
         [] { pine_collection_stop("array", "stale", "E"); }, "engine_invariant", "{}"},
        {"pine_na_stop", [] { pine_na_stop("udt_object", "E"); }, "pine_na_reference",
         R"({"object":"udt_object"})"},
        {"pine_na_stop outside list", [] { pine_na_stop("struct", "E"); }, "engine_invariant",
         "{}"},
        {"pine_limit_stop max", [] { pine_limit_stop("map_pairs", 50000, "E"); },
         "pine_runtime_limit", R"({"limit":"map_pairs","max":50000})"},
        {"pine_limit_stop live_drawings 40",
         [] { pine_limit_stop("live_drawings", 40, "E"); },
         "pine_runtime_limit", R"({"limit":"live_drawings","max":40})"},
        {"pine_limit_stop live_drawings 100",
         [] { pine_limit_stop("live_drawings", 100, "E"); },
         "pine_runtime_limit", R"({"limit":"live_drawings","max":100})"},
        {"pine_limit_stop array_elements",
         [] { pine_limit_stop("array_elements", 100000, "E"); },
         "pine_runtime_limit", R"({"limit":"array_elements","max":100000})"},
        {"pine_limit_stop string_length",
         [] { pine_limit_stop("string_length", 40960, "E"); },
         "pine_runtime_limit", R"({"limit":"string_length","max":40960})"},
        {"pine_limit_stop no max", [] { pine_limit_stop("udt_objects", -1, "E"); },
         "pine_runtime_limit", R"({"limit":"udt_objects"})"},
        {"pine_limit_stop outside list", [] { pine_limit_stop("loop_iterations", 5, "E"); },
         "engine_invariant", "{}"},
        {"pine_unsupported_stop line",
         [] { pine_unsupported_stop("nested_heikinashi_request", 12, "E"); },
         "request_unsupported", R"({"line":12,"reason":"nested_heikinashi_request"})"},
        {"pine_unsupported_stop no line",
         [] { pine_unsupported_stop("lower_tf_lookahead_or_gaps", -1, "E"); },
         "request_unsupported", R"({"reason":"lower_tf_lookahead_or_gaps"})"},
        {"pine_unsupported_stop outside list", [] { pine_unsupported_stop("tick_charts", 1, "E"); },
         "engine_invariant", "{}"},
        {"pine_string_stop", [] { pine_string_stop("substring_out_of_range", "E"); },
         "pine_string_error", R"({"reason":"substring_out_of_range"})"},
        // Generated code writes these two for a str.format call.
        {"pine_string_stop format pattern", [] { pine_string_stop("format_pattern_invalid", "E"); },
         "pine_string_error", R"({"reason":"format_pattern_invalid"})"},
        {"pine_string_stop format argument", [] { pine_string_stop("format_argument_type", "E"); },
         "pine_string_error", R"({"reason":"format_argument_type"})"},
        {"pine_string_stop outside list", [] { pine_string_stop("bad_utf8", "E"); },
         "engine_invariant", "{}"},
        {"pine_engine_invariant", [] { pine_engine_invariant("E"); }, "engine_invariant", "{}"},
    };
    for (const Row& row : rows) {
        const std::string at = std::string("helper ") + row.row + ": ";
        bool thrown = false;
        try {
            row.raise();
        } catch (const std::runtime_error& error) {
            thrown = true;
            const RunFailureValue value = pineforge::classify_run_failure(error);
            CHECK_EQ(at + "code", code_name(value.code), row.code);
            CHECK_EQ(at + "args", args_json(value), row.args);
            CHECK_EQ(at + "what()", error.what(), "E");
        }
        CHECK_EQ(at + "throws a std::runtime_error", thrown ? "thrown" : "not thrown", "thrown");
    }
    std::printf("helpers: %zu helper calls checked\n", std::size(rows));
}

// The record's lifetime on the C ABI.
void record_lifecycle_rows(const std::vector<pineforge::Bar>& minute) {
    CHECK(strategy_get_last_error(nullptr) == nullptr);
    CHECK(strategy_get_last_error_code(nullptr) == nullptr);
    CHECK(strategy_get_last_error_args(nullptr) == nullptr);
    {
        Handle h(rfc::kForged);
        Observed fresh = observe(h.s);
        fresh.trades = 0;
        expect_row("fresh_handle", fresh, {"", "", "", 0, 0});
    }
    {
        // A failed run latches its host: the next run on the handle is refused
        // at configure ("native host already failed", engine_invariant), and
        // that refusal's code -- not the earlier failure's -- rides the text
        // the source layer writes over it.
        Handle h(rfc::kForged);
        h.input("Case", "1");
        expect_row("reuse_failed_handle_first_run", h.run(minute, "1", "1"),
                   {"strategy_runtime_error", "{}", "native x", 1, 1});
        h.input("Case", "0");
        expect_row("reuse_failed_handle_refused", h.run(minute, "1", "1"),
                   {"engine_invariant", "{}",
                    "Pine native adapter failed to configure projected run spec", 1, 0});
    }
    {
        // The generated wrapper's contract (note_run_failure with an entrypoint).
        Handle h(rfc::kForged);
        auto& engine = *static_cast<pineforge::BacktestEngine*>(h.s);
        try {
            pineforge::pine_no_data_stop("request.splits", "c", 2, "what");
        } catch (const std::exception& error) {
            pineforge::note_run_failure(engine, "run_backtest_full", error);
        }
        Observed noted = observe(h.s);
        noted.trades = 0;
        expect_row("wrapper_noted_exception", noted,
                   {"no_data_request", R"({"call":"c","function":"request.splits","line":2})",
                    "run_backtest_full: what", 0, 0});
        pineforge::note_run_failure_unknown(engine, "run_backtest_full");
        Observed unknown = observe(h.s);
        unknown.trades = 0;
        expect_row("wrapper_noted_unknown", unknown,
                   {"engine_unclassified_error", "{}",
                    "run_backtest_full: unknown C++ exception", 0, 0});
        pineforge::clear_run_failure(engine);
        Observed cleared = observe(h.s);
        cleared.trades = 0;
        expect_row("wrapper_cleared", cleared, {"", "", "", 0, 0});
    }
}

// A legacy setter the generated strategy latched (an override value std::stod
// cannot read) refuses the run where the script is prepared: the latched text
// (std::stod's what() differs between C++ libraries, so only its stable prefix
// is pinned), coded setting_rejected without arguments -- the engine knows the
// failure only by its type. The run fails (status 1) and reports nothing.
// helper_stops is such a program: it keeps the text of converter 1.2.0 (its
// provenance.json). What today's converter writes is in coded_setter_rows.
void latched_setting_rows(const std::vector<pineforge::Bar>& minute) {
    Handle h(rfc::kHelpers);
    h.input("Case", "0");
    rfc_helpers::rfc_helpers_strategy_set_override(h.s, "initial_capital", "not a number");
    const Observed got = h.run(minute, "1", "1");
    std::printf("row %-38s code=%s args=%s status=%d trades=%d text=%s\n",
                "legacy_setter_latched", got.code.c_str(), got.args.c_str(), got.status,
                got.trades, json_quote(got.text).c_str());
    CHECK(!got.text_null && !got.code_null && !got.args_null);
    CHECK_EQ("legacy_setter_latched: code", got.code, "setting_rejected");
    CHECK_EQ("legacy_setter_latched: args", got.args, "{}");
    CHECK(got.text.rfind("strategy_set_override: stod", 0) == 0);
    CHECK_EQ("legacy_setter_latched: run status", std::to_string(got.status), "1");
    CHECK_EQ("legacy_setter_latched: report trades", std::to_string(got.trades), "0");
}

// The same program's legacy setter writes its text before any run, as the
// transpiler that emitted the fixture did, without a code: the getters
// read engine_unclassified_error for a text no coded site wrote.
void uncoded_writer_rows() {
    Handle h(rfc::kHelpers);
    rfc_helpers::rfc_helpers_strategy_set_override(h.s, "initial_capital", "not a number");
    Observed got = observe(h.s);
    got.trades = 0;
    std::printf("row %-38s code=%s args=%s status=%d text=%s\n", "uncoded_setter_text",
                got.code.c_str(), got.args.c_str(), got.status, json_quote(got.text).c_str());
    CHECK(!got.text_null && !got.code_null && !got.args_null);
    CHECK(got.text.rfind("strategy_set_override: stod", 0) == 0);
    CHECK_EQ("uncoded_setter_text: code", got.code, "engine_unclassified_error");
    CHECK_EQ("uncoded_setter_text: args", got.args, "{}");
    CHECK_EQ("uncoded_setter_text: status", std::to_string(got.status), "0");
}

// Today's converter reads an override with the checked setter's reader, so its
// legacy setter knows what is wrong and gives the failure its code at once.
// The same record stands before a run and after it.
void coded_setter_rows(const std::vector<pineforge::Bar>& minute) {
    const Expected refused{
        // run_failure.hpp: "a latched setter refusal: setting_rejected with its
        // entrypoint and reason". The reason is a word of the list in
        // docker/run_failure_codes.json.
        "setting_rejected",
        R"({"entrypoint":"strategy_set_override","reason":"unparseable_value"})",
        // docker/README.md, "Known diagnostic limit", and checked_settings.hpp.
        "strategy_set_override: expected a finite decimal number",
        // docs/checked-settings.md: the run doesn't begin, it reports
        // NOT_COMPLETED and its report is empty.
        1, 0};
    Handle h(rfc::kForged);
    h.input("Case", "0");
    rfc_forged::rfc_forged_strategy_set_override(h.s, "initial_capital", "not a number");
    const Observed written = observe(h.s);
    CHECK_EQ("coded_setter_text: code", written.code, refused.code);
    CHECK_EQ("coded_setter_text: args", written.args, refused.args);
    CHECK_EQ("coded_setter_text: English", written.text, refused.text);
    expect_row("coded_setter_latched", h.run(minute, "1", "1"), refused);
}

// The latched setter failure as the transpiler's run-failure-codes emission
// spells it (the contract in run_failure.hpp): its own type derives from
// LatchedSettingsFailure and RunFailureInfo, a RunFailureInfo member is built
// with the (code, args) constructor and copy-assigned, and the exception is
// thrown where the script is prepared. The engine rethrows it as is, so its
// arguments reach the getters.
class CodedLatchedSettingStrategy final : public rfc_forged::GeneratedStrategy {
public:
    struct Latched : pineforge::checked_settings::LatchedSettingsFailure,
                     pineforge::RunFailureInfo {
        Latched(const std::string& text, const pineforge::RunFailureInfo& info)
            : pineforge::checked_settings::LatchedSettingsFailure(text),
              pineforge::RunFailureInfo(info) {}
    };
    pineforge::RunFailureInfo info{RunFailureCode::none, {}};
    void prepare_script_run(const pineforge::Bar*, int, bool) override {
        info = pineforge::RunFailureInfo(
            RunFailureCode::setting_rejected,
            {{"entrypoint", "strategy_set_input"}, {"reason", "expected_integer"}});
        throw Latched("strategy_set_input: Case: expected an integer", info);
    }
};

void coded_latched_setting_rows(const std::vector<pineforge::Bar>& minute) {
    auto* strategy = new CodedLatchedSettingStrategy();
    void* s = static_cast<rfc_forged::GeneratedStrategy*>(strategy);
    std::vector<pineforge::Bar> bars = minute;
    pineforge::ReportC report{};
    rfc::kForged.run_full(s, bars.data(), static_cast<int>(bars.size()), "1", "1", 0, 4,
                          PF_MAGNIFIER_ENDPOINTS, &report);
    Observed got = observe(s);
    got.trades = report.total_trades;
    rfc::kForged.report_free(&report);
    expect_row("coded_latched_setting", got,
               {"setting_rejected",
                R"({"entrypoint":"strategy_set_input","reason":"expected_integer"})",
                "strategy_set_input: Case: expected an integer", 1, 0});
    CHECK_EQ("coded_latched_setting: member", code_name(strategy->info.run_failure().code),
             "setting_rejected");
    rfc::kForged.free(s);
}

// A native host that records its own failure and then throws a non-standard
// exception from on_native_applied: the catch-all keeps the record, an empty
// text included, rather than writing "native applied callback exception".
class RecordThenThrowHost final : public pineforge::NativeStrategyHost {
public:
    const char* text = "";
    int bars = 0;
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {
        if (bars++ == 0) {
            submit_market(pineforge::native_order::Request{
                pineforge::order_action::Transact{1.0}, "buy", ""});
        }
    }
    void on_native_applied(const pineforge::native_order::ExecutionAppliedEvent&,
                           const pineforge::NativeDecisionContext&) override {
        pineforge::note_run_failure(*this, text, RunFailureCode::strategy_runtime_error);
        throw 42;
    }
};

// A failure inside execute_current, here the host's terms hook running out of
// memory while the request settles: the frame keeps its own text and carries
// that failure's code.
class TermsThrowHost final : public pineforge::NativeStrategyHost {
public:
    int bars = 0;
    bool executed = false;
    pineforge::native_order::ExecutionTerms resolve_execution_terms(
            const pineforge::NativeExecutionTermsFacts&) const override {
        throw std::bad_alloc();
    }
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {
        if (bars++ != 0) return;
        const auto submitted = submit_market(pineforge::native_order::Request{
            pineforge::order_action::Transact{1.0}, "buy", ""});
        if (!submitted.handle) return;
        executed = true;
        (void)execute_current(pineforge::NativeCurrentExecution{
            *submitted.handle, pineforge::NativeCurrentPriceRule::AsPresented});
    }
};

// A native host whose bar callback throws a standard exception: the code is
// the classifier's answer by type.
class StdThrowHost final : public pineforge::NativeStrategyHost {
public:
    bool bad_alloc = true;
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {
        if (bad_alloc) throw std::bad_alloc();
        throw std::logic_error("host invariant");
    }
};

void recorded_failure_rows() {
    using pineforge::NativeSetupStatus;
    const auto bars = rfc::native_bars();
    for (const char* text : {"host stop", ""}) {
        RecordThenThrowHost host;
        host.text = text;
        CHECK(host.configure_native(rfc::native_spec("rfc-native-record-then-throw")).status
              == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        expect_row(*text ? "native_recorded_then_nonstd_throw"
                         : "native_recorded_empty_then_nonstd_throw",
                   observe(rfc::as_handle(host)), {"strategy_runtime_error", "{}", text, 1, -1});
    }
    {
        // A C entry point refused on a host whose run failed keeps the run's
        // own text and code.
        rfc::AppliedThrowHost host;
        CHECK(host.configure_native(rfc::native_spec("rfc-native-failed-setter")).status
              == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK_EQ("setter on a failed host",
                 std::to_string(strategy_set_native_security_feed(rfc::as_handle(host), "5",
                                                                  nullptr, 0)),
                 "-1");
        expect_row("native_failed_host_setter_keeps_run", observe(rfc::as_handle(host)),
                   {"engine_unclassified_error", "{}", "native applied callback exception", 1,
                    -1});
    }
    {
        TermsThrowHost host;
        CHECK(host.configure_native(rfc::native_spec("rfc-native-terms-throw")).status
              == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(host.executed);
        expect_row("native_current_execution_carries_cause", observe(rfc::as_handle(host)),
                   {"out_of_memory", "{}", "native current execution failed", 1, -1});
    }
    for (const bool bad_alloc : {true, false}) {
        StdThrowHost host;
        host.bad_alloc = bad_alloc;
        CHECK(host.configure_native(rfc::native_spec("rfc-native-std-throw")).status
              == NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        if (bad_alloc) {
            expect_row("native_bar_bad_alloc", observe(rfc::as_handle(host)),
                       {"out_of_memory", "{}", "std::bad_alloc", 1, -1});
        } else {
            expect_row("native_bar_logic_error", observe(rfc::as_handle(host)),
                       {"engine_invariant", "{}", "host invariant", 1, -1});
        }
    }
}

// A stream entry point's refusal: a confirmed bar pushed out of order after
// the warmup returns -1 and leaves an input-class code beside its text.
void stream_refusal_rows(const std::vector<pineforge::Bar>& minute) {
    Handle h(rfc::kForged);
    h.input("Case", "0");
    strategy_set_syminfo_timezone(h.s, "UTC");
    const auto* warmup = reinterpret_cast<const pf_bar_t*>(minute.data());
    CHECK_EQ("stream begin", std::to_string(strategy_stream_begin(h.s, warmup, 10, "1", "1")),
             "0");
    pf_bar_t stale{};
    std::memcpy(&stale, &minute[3], sizeof stale);
    CHECK_EQ("stream push out of order", std::to_string(strategy_stream_push_bar(h.s, &stale)),
             "-1");
    Observed got = observe(h.s);
    got.trades = -1;
    // expectation corrected: these words alone -> with the time of the bar and of the newest one, because a refusal
    // says which bar it means and what to do ("the text names it", below).
    expect_row("stream_bar_out_of_order", got,
               {"stream_input_rejected", "{}",
                "native confirmed bar timestamp is out of order or off the input grid: it opens at 2026-01-05 00:03 "
                "(UTC), ahead of the run's newest bar, which opened at 2026-01-05 00:09 (UTC)", 1, -1});

    // Bars of an hour from 9:30 on can't have a print at noon. The text says where they open, and what to do.
    Handle hours(rfc::kForged);
    hours.input("Case", "0");
    strategy_set_syminfo_timezone(hours.s, "UTC");
    strategy_set_syminfo_session(hours.s, "0930-1200,1300-1600");
    pf_bar_t morning[4]{};
    const int opens[]{570, 630, 690, 720};
    for (std::size_t i = 0; i < 4; ++i) {
        std::memcpy(&morning[i], &minute[i], sizeof morning[i]);
        morning[i].timestamp = minute[0].timestamp + opens[i] * std::int64_t{60'000};
    }
    CHECK_EQ("stream begin with hours", std::to_string(strategy_stream_begin(hours.s, morning, 3, "60", "60")), "0");
    CHECK_EQ("stream push of a print at noon", std::to_string(strategy_stream_push_bar(hours.s, morning + 3)), "-1");
    got = observe(hours.s);
    got.trades = -1;
    // expectation corrected: "the feed's bars open at ... there" -> "by the run's hours the bars around it open at ...",
    // because a feed's bars can open elsewhere, where the run was given other hours than the feed has.
    expect_row("stream_bar_beside_the_grid", got,
               {"stream_input_rejected", "{}",
                "native confirmed bar timestamp is out of order or off the input grid: it opens at 2026-01-05 12:00 "
                "(UTC), and by the run's hours the bars around it open at 2026-01-05 11:30 (UTC) and at 2026-01-05 "
                "13:00 (UTC). A closing print has to fit the feed's own bars: leave it out, or send shorter bars", 1, -1});

    // The minute of the last warmup bar once more: the text names it.
    Handle again(rfc::kForged);
    again.input("Case", "0");
    strategy_set_syminfo_timezone(again.s, "UTC");
    CHECK_EQ("second stream begin", std::to_string(strategy_stream_begin(again.s, warmup, 10, "1", "1")), "0");
    CHECK_EQ("stream push of a second bar", std::to_string(strategy_stream_push_bar(again.s, warmup + 9)), "-1");
    got = observe(again.s);
    got.trades = -1;
    expect_row("stream_second_bar_with_a_time", got,
               {"stream_input_rejected", "{}",
                "native confirmed bar timestamp is out of order or off the input grid: a bar with this time has come "
                "already, 2026-01-05 00:09 (UTC)", 1, -1});

    // Hours can go on for a while behind their close, as for an auction. A program on the native interface joins no
    // rows there, live or over history, so the text says where such a row belongs.
    // expectation corrected: the same refusal of a script's run -> of a native program's, because a script's run takes
    // the row now (tests/test_live_rows_behind_close.cpp).
    rfc::QuietHost behind;
    auto spec = rfc::native_spec("rfc-native-behind-a-close");
    spec.session = "0000-0010E0000-0015";
    spec.script_tf = "5";
    CHECK(behind.configure_native(spec).status == pineforge::NativeSetupStatus::Applied);
    const auto handle = rfc::as_handle(behind);
    CHECK_EQ("third stream begin", std::to_string(strategy_stream_begin(handle, warmup, 10, "1", "5")), "0");
    CHECK_EQ("stream push behind a close", std::to_string(strategy_stream_push_bar(handle, warmup + 12)), "-1");
    got = observe(handle);
    got.trades = -1;
    expect_row("stream_bar_behind_a_close", got,
               {"chart_bars_rejected", R"({"field":"timestamp","reason":"not_canonical_slot"})",
                "native confirmed bar timestamp is not a canonical slot label: 2026-01-05 00:12 (UTC) lies behind a "
                "close where the hours go on for a while, so it belongs to the last bar in front of that close. A live "
                "run takes the two only as one bar: join them, or leave this one out", 1, -1});
}

// An external native module's text-only note_error, the form it had before
// run-failure codes, still compiles and reads engine_unclassified_error.
class ModuleHost : public pineforge::NativeStrategyHost {
public:
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {}
};

void native_module_rows() {
    pineforge::native_module::Module<ModuleHost> module;
    CHECK(module.configure_native(rfc::native_spec("rfc-native-module")).status
          == pineforge::NativeSetupStatus::Applied);
    module.note_error("module text");
    Observed member = observe(rfc::as_handle(module));
    member.trades = 0;
    expect_row("native_module_note_error_text", member,
               {"engine_unclassified_error", "{}", "module text", 0, 0});
    pineforge::native_module::note_error<ModuleHost>(rfc::as_handle(module), "module free text");
    Observed free_form = observe(rfc::as_handle(module));
    free_form.trades = 0;
    expect_row("native_module_free_note_error_text", free_form,
               {"engine_unclassified_error", "{}", "module free text", 0, 0});
}

// The kernel without a Pine source layer (native hosts): its own bar
// preflight, and the catch (...) sites that latched a failure with no text
// before run-failure codes (base 7a1f01c0 reported "" for these runs; the
// texts are new English, engine_unclassified_error).
void native_host_rows() {
    using pineforge::NativeSetupStatus;
    {
        rfc::QuietHost host;
        CHECK(host.configure_native(rfc::native_spec("rfc-native-preflight")).status
              == NativeSetupStatus::Applied);
        auto bars = rfc::native_bars();
        bars[1].timestamp = bars[0].timestamp;
        host.run(bars.data(), static_cast<int>(bars.size()));
        expect_row("native_preflight_duplicate_timestamp", observe(rfc::as_handle(host)),
                   {"chart_bars_rejected",
                    R"({"field":"timestamp","index":1,"reason":"not_increasing"})",
                    "bar[1].timestamp must be strictly increasing", 1, -1});
    }
    {
        rfc::AppliedThrowHost host;
        CHECK(host.configure_native(rfc::native_spec("rfc-native-applied")).status
              == NativeSetupStatus::Applied);
        const auto bars = rfc::native_bars();
        host.run(bars.data(), static_cast<int>(bars.size()));
        expect_row("native_applied_callback_nonstd_throw", observe(rfc::as_handle(host)),
                   {"engine_unclassified_error", "{}", "native applied callback exception", 1,
                    -1});
    }
    {
        rfc::RecalcThrowHost host;
        auto spec = rfc::native_spec("rfc-native-recalculation");
        spec.calculation = pineforge::NativeCalculationTrigger::BarCloseAndFills;
        CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
        const auto bars = rfc::native_bars();
        host.run(bars.data(), static_cast<int>(bars.size()));
        expect_row("native_recalculation_nonstd_throw", observe(rfc::as_handle(host)),
                   {"engine_unclassified_error", "{}", "native recalculation callback exception",
                    1, -1});
    }
    {
        // The C setter on the host's own handle from inside the run: -1, and
        // the refusal it used to swallow is now the handle's failure. The
        // refusal ends the run, which is then a failed one. On base this run
        // read as a success with an empty text.
        rfc::MutationHost host;
        Observed at_setter;
        host.after_setter = [](pf_strategy_t s, void* context) {
            *static_cast<Observed*>(context) = observe(s);
        };
        host.after_setter_context = &at_setter;
        CHECK(host.configure_native(rfc::native_spec("rfc-native-mutation")).status
              == NativeSetupStatus::Applied);
        const auto bars = rfc::native_bars();
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK_EQ("native in-run setter result", std::to_string(host.setter_result), "-1");
        // expectation corrected: 0 -> 1, because a run that a refused setter has ended
        // is a failed one.
        expect_row("native_in_run_mutation_at_setter", at_setter,
                   {"engine_unclassified_error", "{}",
                    "native host refuses source mutation: set_native_security_feed", 1, -1});
        // expectation corrected: 0 -> 1, because a run that a refused setter has ended
        // is a failed one.
        expect_row("native_in_run_mutation_after_run", observe(rfc::as_handle(host)),
                   {"engine_unclassified_error", "{}",
                    "native host refuses source mutation: set_native_security_feed", 1, -1});
    }
}

// ---------------------------------------------------------------------------
// The adapter's run-spec refusal names its field when known. The switch below
// names every enumerator without a default and is compiled with -Wswitch as an
// error, so a field added to NativeRunSpecField fails this test until it is
// mapped here (and in run_spec_field_failure).

struct FieldExpectation {
    const char* code;
    const char* args;
};

// The 75 fields include country, session corrections and holidays.
constexpr int kNativeRunSpecFieldCount = 75;
static_assert(static_cast<int>(pineforge::NativeRunSpecField::SessionHolidays)
                  == kNativeRunSpecFieldCount - 1,
              "a NativeRunSpecField enumerator was added or removed: map it below");

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
#endif
FieldExpectation expected_field_failure(pineforge::NativeRunSpecField field) {
    using F = pineforge::NativeRunSpecField;
    switch (field) {
    // The symbol's catalog metadata.
    case F::Ticker: return {"symbol_metadata_rejected", R"({"field":"ticker"})"};
    case F::TickerId: return {"symbol_metadata_rejected", R"({"field":"ticker_id"})"};
    case F::Type: return {"symbol_metadata_rejected", R"({"field":"type"})"};
    case F::Currency: return {"symbol_metadata_rejected", R"({"field":"currency"})"};
    case F::BaseCurrency: return {"symbol_metadata_rejected", R"({"field":"base_currency"})"};
    case F::Description: return {"symbol_metadata_rejected", R"({"field":"description"})"};
    case F::Country: return {"symbol_metadata_rejected", R"({"field":"country"})"};
    case F::SessionCorrections: return {"symbol_metadata_rejected", R"({"field":"session_corrections"})"};
    case F::SessionHolidays: return {"symbol_metadata_rejected", R"({"field":"session_holidays"})"};
    case F::VolumeType: return {"symbol_metadata_rejected", R"({"field":"volume_type"})"};
    case F::Timezone: return {"symbol_metadata_rejected", R"({"field":"timezone"})"};
    case F::Session: return {"symbol_metadata_rejected", R"({"field":"session"})"};
    case F::ChartTimezone: return {"symbol_metadata_rejected", R"({"field":"chart_timezone"})"};
    case F::PointValue: return {"symbol_metadata_rejected", R"({"field":"point_value"})"};
    case F::AccountFx: return {"symbol_metadata_rejected", R"({"field":"account_fx"})"};
    case F::PriceTick: return {"symbol_metadata_rejected", R"({"field":"price_tick"})"};
    case F::QuantityGrid: return {"lot_grid_rejected", "{}"};
    // The strategy() declaration and its overrides.
    case F::InitialCapital: return {"strategy_settings_rejected", R"({"field":"initial_capital"})"};
    case F::SlippageTicks: return {"strategy_settings_rejected", R"({"field":"slippage_ticks"})"};
    case F::FeeKind: return {"strategy_settings_rejected", R"({"field":"fee_kind"})"};
    case F::FeeValue: return {"strategy_settings_rejected", R"({"field":"fee_value"})"};
    case F::CloseExecution:
        return {"strategy_settings_rejected", R"({"field":"close_execution"})"};
    case F::MaxAbsUnits: return {"strategy_settings_rejected", R"({"field":"max_abs_units"})"};
    case F::MaxOpenLots: return {"strategy_settings_rejected", R"({"field":"max_open_lots"})"};
    case F::AllowedOpenDirections:
        return {"strategy_settings_rejected", R"({"field":"allowed_open_directions"})"};
    case F::InitialMarginFraction:
        return {"strategy_settings_rejected", R"({"field":"initial_margin_fraction"})"};
    case F::PriceGrid: return {"strategy_settings_rejected", R"({"field":"price_grid"})"};
    case F::GridRounding: return {"strategy_settings_rejected", R"({"field":"grid_rounding"})"};
    case F::MarginModel: return {"strategy_settings_rejected", R"({"field":"margin_model"})"};
    case F::MarginInitial: return {"strategy_settings_rejected", R"({"field":"margin_initial"})"};
    case F::MarginMaintenance:
        return {"strategy_settings_rejected", R"({"field":"margin_maintenance"})"};
    case F::MarginSizing: return {"strategy_settings_rejected", R"({"field":"margin_sizing"})"};
    case F::MarginCallMultiple:
        return {"strategy_settings_rejected", R"({"field":"margin_call_multiple"})"};
    case F::MarginMinUnits:
        return {"strategy_settings_rejected", R"({"field":"margin_min_units"})"};
    case F::MarginCheck: return {"strategy_settings_rejected", R"({"field":"margin_check"})"};
    case F::MarginEquityBasis:
        return {"strategy_settings_rejected", R"({"field":"margin_equity_basis"})"};
    case F::MarginLevelBase:
        return {"strategy_settings_rejected", R"({"field":"margin_level_base"})"};
    case F::Calculation: return {"strategy_settings_rejected", R"({"field":"calculation"})"};
    case F::OpenBarView: return {"strategy_settings_rejected", R"({"field":"open_bar_view"})"};
    case F::RiskLimits: return {"strategy_settings_rejected", R"({"field":"risk_limits"})"};
    case F::RiskDrawdown: return {"strategy_settings_rejected", R"({"field":"risk_drawdown"})"};
    case F::RiskIntradayLoss:
        return {"strategy_settings_rejected", R"({"field":"risk_intraday_loss"})"};
    case F::RiskLossDays: return {"strategy_settings_rejected", R"({"field":"risk_loss_days"})"};
    case F::RiskFillsPerDay:
        return {"strategy_settings_rejected", R"({"field":"risk_fills_per_day"})"};
    case F::RiskDayBasis: return {"strategy_settings_rejected", R"({"field":"risk_day_basis"})"};
    case F::RiskAction: return {"strategy_settings_rejected", R"({"field":"risk_action"})"};
    case F::QuantityTolerance:
        return {"strategy_settings_rejected", R"({"field":"quantity_tolerance"})"};
    // The run request's own options.
    case F::InputTimeframe: return {"run_options_rejected", R"({"option":"input_timeframe"})"};
    case F::ScriptTimeframe: return {"run_options_rejected", R"({"option":"script_timeframe"})"};
    case F::IntrabarTimeframe:
        return {"run_options_rejected", R"({"option":"intrabar_timeframe"})"};
    case F::IntrabarSamples: return {"run_options_rejected", R"({"option":"intrabar_samples"})"};
    case F::IntrabarDistribution:
        return {"run_options_rejected", R"({"option":"intrabar_distribution"})"};
    case F::IntrabarVolumeSamples:
        return {"run_options_rejected", R"({"option":"intrabar_volume_samples"})"};
    case F::IntrabarSampleEligibility:
        return {"run_options_rejected", R"({"option":"intrabar_sample_eligibility"})"};
    case F::PathOrder: return {"run_options_rejected", R"({"option":"path_order"})"};
    // Another symbol's feed series the kernel refused.
    case F::InstrumentFeedInstrument:
        return {"symbol_feeds_refused",
                R"({"field":"instrument_feed_instrument","reason":"kernel_refused_series"})"};
    case F::InstrumentFeedTimeframe:
        return {"symbol_feeds_refused",
                R"({"field":"instrument_feed_timeframe","reason":"kernel_refused_series"})"};
    case F::InstrumentFeedBars:
        return {"symbol_feeds_refused",
                R"({"field":"instrument_feed_bars","reason":"kernel_refused_series"})"};
    case F::InstrumentFeedClose:
        return {"symbol_feeds_refused",
                R"({"field":"instrument_feed_close","reason":"kernel_refused_series"})"};
    case F::InstrumentFeedColumns:
        return {"symbol_feeds_refused",
                R"({"field":"instrument_feed_columns","reason":"kernel_refused_series"})"};
    case F::SubscriptionInstrument:
        return {"symbol_feeds_refused",
                R"({"field":"subscription_instrument","reason":"kernel_refused_series"})"};
    // What the adapter builds itself: a refusal is an engine bug.
    case F::None:
    case F::SessionKey:
    case F::RunNumber:
    case F::AbortReporting:
    case F::TimeframeUndetected:
    case F::SlotLabelPolicy:
    case F::LegacyTolerance:
    case F::ReportPolicy:
    case F::SubscriptionTimeframe:
    case F::SubscriptionBars:
    case F::AuxiliaryFeedTimeframe:
    case F::AuxiliaryFeedBars:
    case F::SubscriptionSource:
    case F::EventRetention:
        return {"engine_invariant", "{}"};
    }
    return {"<unmapped field>", "<unmapped field>"};
}
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

void run_spec_field_rows() {
    std::map<std::string, int> per_code;
    for (int value = 0; value < kNativeRunSpecFieldCount; ++value) {
        const auto field = static_cast<pineforge::NativeRunSpecField>(value);
        const FieldExpectation want = expected_field_failure(field);
        const RunFailureValue got = pineforge::source::run_spec_field_failure(field);
        const std::string at = "run spec field " + std::to_string(value) + ": ";
        CHECK_EQ(at + "code", code_name(got.code), want.code);
        CHECK_EQ(at + "args", args_json(got), want.args);
        ++per_code[code_name(got.code)];
    }
    for (const int value : {kNativeRunSpecFieldCount, 200, 255}) {
        const RunFailureValue got = pineforge::source::run_spec_field_failure(
            static_cast<pineforge::NativeRunSpecField>(value));
        const std::string at = "out-of-range run spec field " + std::to_string(value) + ": ";
        CHECK_EQ(at + "code", code_name(got.code), "engine_invariant");
        CHECK_EQ(at + "args", args_json(got), "{}");
    }
    std::printf("run spec fields: %d mapped:", kNativeRunSpecFieldCount);
    for (const auto& [code, count] : per_code) std::printf(" %s=%d", code.c_str(), count);
    std::printf("\n");
}

// ---------------------------------------------------------------------------
// The registry the library validates against is the catalog
// docker/run_failure_codes.json, read here at run time.

struct Json {
    enum class Kind { null, boolean, number, string, array, object };
    Kind kind = Kind::null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object;  // in document order

    const Json* find(const std::string& key) const {
        for (const auto& entry : object) {
            if (entry.first == key) return &entry.second;
        }
        return nullptr;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string& text) : text_(text) {}

    Json document() {
        Json value = parse();
        skip();
        if (pos_ != text_.size()) fail("trailing bytes");
        return value;
    }

private:
    const std::string& text_;
    std::size_t pos_ = 0;

    [[noreturn]] void fail(const char* why) const {
        throw std::runtime_error(std::string("catalog JSON: ") + why + " at byte "
                                 + std::to_string(pos_));
    }
    void skip() {
        while (pos_ < text_.size()
               && (text_[pos_] == ' ' || text_[pos_] == '\n' || text_[pos_] == '\r'
                   || text_[pos_] == '\t')) {
            ++pos_;
        }
    }
    char next() {
        if (pos_ >= text_.size()) fail("unexpected end");
        return text_[pos_++];
    }
    bool literal(const char* word) {
        const std::size_t length = std::strlen(word);
        if (text_.compare(pos_, length, word) != 0) return false;
        pos_ += length;
        return true;
    }
    static void append_utf8(std::string& out, std::uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    std::uint32_t hex4() {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = next();
            value <<= 4;
            if (c >= '0' && c <= '9') value |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') value |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= static_cast<std::uint32_t>(c - 'A' + 10);
            else fail("bad \\u escape");
        }
        return value;
    }
    std::string string_value() {
        if (next() != '"') fail("expected a string");
        std::string out;
        for (;;) {
            const char c = next();
            if (c == '"') return out;
            if (c != '\\') {
                out += c;
                continue;
            }
            const char escape = next();
            switch (escape) {
            case '"': case '\\': case '/': out += escape; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                std::uint32_t cp = hex4();
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (next() != '\\' || next() != 'u') fail("lone surrogate");
                    const std::uint32_t low = hex4();
                    if (low < 0xDC00 || low > 0xDFFF) fail("bad surrogate pair");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                }
                append_utf8(out, cp);
                break;
            }
            default: fail("bad escape");
            }
        }
    }
    Json parse() {
        skip();
        if (pos_ >= text_.size()) fail("unexpected end");
        Json value;
        const char c = text_[pos_];
        if (c == '{') {
            value.kind = Json::Kind::object;
            ++pos_;
            skip();
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                return value;
            }
            for (;;) {
                skip();
                std::string key = string_value();
                skip();
                if (next() != ':') fail("expected ':'");
                value.object.emplace_back(std::move(key), parse());
                skip();
                const char separator = next();
                if (separator == '}') return value;
                if (separator != ',') fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            value.kind = Json::Kind::array;
            ++pos_;
            skip();
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                return value;
            }
            for (;;) {
                value.array.push_back(parse());
                skip();
                const char separator = next();
                if (separator == ']') return value;
                if (separator != ',') fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            value.kind = Json::Kind::string;
            value.string = string_value();
            return value;
        }
        if (literal("true")) {
            value.kind = Json::Kind::boolean;
            value.boolean = true;
            return value;
        }
        if (literal("false")) {
            value.kind = Json::Kind::boolean;
            return value;
        }
        if (literal("null")) return value;
        const char* begin = text_.c_str() + pos_;
        char* end = nullptr;
        value.kind = Json::Kind::number;
        value.number = std::strtod(begin, &end);
        if (end == begin) fail("unexpected character");
        pos_ += static_cast<std::size_t>(end - begin);
        return value;
    }
};

const char* class_name(RunFailureClass cls) {
    switch (cls) {
    case RunFailureClass::strategy: return "strategy";
    case RunFailureClass::strategy_limit: return "strategy_limit";
    case RunFailureClass::no_data: return "no_data";
    case RunFailureClass::symbol_metadata: return "symbol_metadata";
    case RunFailureClass::symbol_feeds: return "symbol_feeds";
    case RunFailureClass::input: return "input";
    case RunFailureClass::unsupported: return "unsupported";
    case RunFailureClass::resource: return "resource";
    case RunFailureClass::engine_fault: return "engine_fault";
    }
    return "<unknown class>";
}

struct ArgSpec {
    std::string name;
    std::string kind;
    bool optional = false;
    std::vector<std::string> values;
};

// A value the arg's kind accepts, and the JSON it canonicalizes to.
RunFailureArg sample_arg(const ArgSpec& spec, std::string& json_value) {
    if (spec.kind == "boolean") {
        json_value = "true";
        return RunFailureArg(spec.name.c_str(), true);
    }
    if (spec.kind == "integer") {
        json_value = "7";
        return RunFailureArg(spec.name.c_str(), std::int64_t{7});
    }
    if (spec.kind == "number") {
        json_value = "1.5";
        return RunFailureArg(spec.name.c_str(), 1.5);
    }
    // Decimal text is also valid for string contracts that refine their
    // values to uint64_t; the registry still checks the declared string kind.
    std::string text = spec.kind == "string" ? "7" : "sample_text";
    if (spec.kind == "vocab") text = spec.values.front();
    if (spec.kind == "pine_source") text = R"(request.financial("NASDAQ:US_EQ_A", "EPS", ...))";
    if (spec.kind == "symbol") text = "BINANCE:ETHUSDT";
    if (spec.kind == "timeframe") text = "60";
    json_value = json_quote(text);
    return RunFailureArg(spec.name.c_str(), text);
}

void check_code_arg_specs(RunFailureCode code, const std::string& name,
                         std::vector<ArgSpec> specs) {
    const std::string at = "catalog " + name + ": ";
    std::sort(specs.begin(), specs.end(),
              [](const ArgSpec& l, const ArgSpec& r) { return l.name < r.name; });

    const auto expect = [&](const std::string& what, const RunFailureArgs& raised,
                            RunFailureCode want_code, const std::string& want_args) {
        const RunFailureValue value = pineforge::make_run_failure(code, raised);
        CHECK_EQ(at + what + ": code", code_name(value.code), code_name(want_code));
        CHECK_EQ(at + what + ": args", args_json(value), want_args);
    };
    const RunFailureCode invariant = RunFailureCode::engine_invariant;

    // Every declared arg, then the required ones alone: the code stands, the
    // arguments come back as canonical JSON (keys sorted, no whitespace).
    RunFailureArgs all, required;
    std::string all_json = "{", required_json = "{";
    for (const ArgSpec& spec : specs) {
        std::string value_json;
        RunFailureArg arg = sample_arg(spec, value_json);
        const std::string member = json_quote(spec.name) + ":" + value_json;
        all_json += (all_json.size() > 1 ? "," : "") + member;
        all.push_back(arg);
        if (!spec.optional) {
            required_json += (required_json.size() > 1 ? "," : "") + member;
            required.push_back(arg);
        }
    }
    all_json += "}";
    required_json += "}";
    expect("every arg", all, code, all_json);
    expect("required args", required, code, required_json);

    // Each required arg left out; an undeclared arg; a repeated arg.
    for (std::size_t i = 0; i < required.size(); ++i) {
        RunFailureArgs missing = required;
        missing.erase(missing.begin() + static_cast<std::ptrdiff_t>(i));
        expect(std::string("without ") + required[i].name, missing, invariant, "{}");
    }
    RunFailureArgs undeclared = all;
    undeclared.emplace_back("not_an_argument", "x");
    expect("undeclared arg", undeclared, invariant, "{}");
    if (!all.empty()) {
        RunFailureArgs repeated = all;
        repeated.push_back(all.front());
        expect("repeated arg", repeated, invariant, "{}");
    }

    // Kinds and closed lists, one arg at a time.
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const ArgSpec& spec = specs[i];
        const auto with = [&](RunFailureArg replacement) {
            RunFailureArgs raised = all;
            raised[i] = std::move(replacement);
            return raised;
        };
        const char* arg = spec.name.c_str();
        if (spec.kind == "vocab") {
            for (const std::string& value : spec.values) {
                const RunFailureValue got = pineforge::make_run_failure(code, with({arg, value}));
                CHECK_EQ(at + spec.name + "=" + value + " accepted", code_name(got.code), name);
            }
            expect(spec.name + " outside its list", with({arg, "not_a_listed_value"}), invariant,
                   "{}");
            expect(spec.name + " as an integer", with({arg, std::int64_t{1}}), invariant, "{}");
            expect(spec.name + " as a boolean", with({arg, true}), invariant, "{}");
            expect(spec.name + " as a null", with({arg, nullptr}), invariant, "{}");
        } else if (spec.kind == "boolean") {
            expect(spec.name + " as text", with({arg, "true"}), invariant, "{}");
            expect(spec.name + " as an integer", with({arg, 1}), invariant, "{}");
            expect(spec.name + " as a number", with({arg, 1.0}), invariant, "{}");
            expect(spec.name + " as a null", with({arg, nullptr}), invariant, "{}");
            const auto got = pineforge::make_run_failure(code, with({arg, false}));
            CHECK_EQ(at + spec.name + " false accepted", code_name(got.code), name);
        } else if (spec.kind == "integer") {
            expect(spec.name + " as text", with({arg, "7"}), invariant, "{}");
            expect(spec.name + " as a number", with({arg, 7.5}), invariant, "{}");
            expect(spec.name + " as a boolean", with({arg, true}), invariant, "{}");
            expect(spec.name + " as a null", with({arg, nullptr}), invariant, "{}");
        } else if (spec.kind == "number") {
            expect(spec.name + " as text", with({arg, "1.5"}), invariant, "{}");
            expect(spec.name + " not finite",
                   with({arg, std::numeric_limits<double>::quiet_NaN()}), invariant, "{}");
            expect(spec.name + " infinite",
                   with({arg, std::numeric_limits<double>::infinity()}), invariant, "{}");
            expect(spec.name + " as a boolean", with({arg, true}), invariant, "{}");
            expect(spec.name + " as a null", with({arg, nullptr}), invariant, "{}");
        } else if (spec.kind == "string") {
            expect(spec.name + " as an integer", with({arg, std::int64_t{1}}), invariant, "{}");
            expect(spec.name + " as a number", with({arg, 1.5}), invariant, "{}");
            expect(spec.name + " as a boolean", with({arg, true}), invariant, "{}");
            expect(spec.name + " as a null", with({arg, nullptr}), invariant, "{}");
        } else if (spec.kind == "nullable_string") {
            expect(spec.name + " as an integer", with({arg, std::int64_t{1}}), invariant, "{}");
            expect(spec.name + " as a boolean", with({arg, true}), invariant, "{}");
            const RunFailureValue got = pineforge::make_run_failure(code, with({arg, nullptr}));
            CHECK_EQ(at + spec.name + " as a null accepted", code_name(got.code), name);
        } else if (spec.kind == "scalar") {
            const auto accepts = [&](const std::string& what, RunFailureArg replacement) {
                const RunFailureValue got =
                    pineforge::make_run_failure(code, with(std::move(replacement)));
                CHECK_EQ(at + spec.name + " as " + what + " accepted", code_name(got.code), name);
            };
            accepts("an integer", {arg, std::int64_t{-3}});
            accepts("true", {arg, true});
            accepts("false", {arg, false});
            accepts("a null", {arg, nullptr});
            accepts("a finite number", {arg, 2.5});
            expect(spec.name + " as NaN", with({arg, std::numeric_limits<double>::quiet_NaN()}),
                   invariant, "{}");
            expect(spec.name + " as infinity",
                   with({arg, std::numeric_limits<double>::infinity()}), invariant, "{}");
        } else {
            expect(spec.name + " as an integer", with({arg, std::int64_t{1}}), invariant, "{}");
            expect(spec.name + " as a boolean", with({arg, true}), invariant, "{}");
            expect(spec.name + " as a null", with({arg, nullptr}), invariant, "{}");
        }
    }
}

void check_code_args(RunFailureCode code, const std::string& name, const Json* args) {
    const std::string at = "catalog " + name + ": ";
    std::vector<ArgSpec> specs;
    if (args != nullptr) {
        for (const auto& [arg_name, arg] : args->object) {
            ArgSpec spec;
            spec.name = arg_name;
            const Json* kind = arg.find("kind");
            const Json* optional = arg.find("optional");
            const Json* values = arg.find("values");
            spec.kind = kind ? kind->string : "";
            spec.optional = optional && optional->boolean;
            if (values) {
                for (const Json& value : values->array) spec.values.push_back(value.string);
            }
            CHECK_EQ(at + arg_name + " has a kind", spec.kind.empty() ? "none" : "kind", "kind");
            CHECK_EQ(at + arg_name + " vocab has values",
                     spec.kind == "vocab" && spec.values.empty() ? "empty" : "ok", "ok");
            specs.push_back(std::move(spec));
        }
    }
    check_code_arg_specs(code, name, std::move(specs));
}

// ---------------------------------------------------------------------------
// The selected-window vocabulary: the generic string, nullable_string and
// scalar kinds, a boolean and a null written as JSON true/false/null (never as
// strings), and the old kinds and codes keeping their bytes beside them. The
// values here are written out, not read from the catalog, so a catalog edit
// that changes a documented class or argument is caught.

void wv_expect(const std::string& what, RunFailureCode code, const RunFailureArgs& args,
               RunFailureCode want_code, const std::string& want_args) {
    const RunFailureValue got = pineforge::make_run_failure(code, args);
    CHECK_EQ(what + ": code", code_name(got.code), code_name(want_code));
    CHECK_EQ(what + ": args", args_json(got), want_args);
}

void window_vocabulary_rows() {
    using Code = RunFailureCode;
    const Code invariant = Code::engine_invariant;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // The old kinds and types keep their values; the new ones are appended.
    const auto number_of = [](auto value) { return std::to_string(static_cast<int>(value)); };
    using Kind = pineforge::RunFailureArgKind;
    using Type = RunFailureArg::Type;
    CHECK_EQ("kind identifier", number_of(Kind::identifier), "0");
    CHECK_EQ("kind keyword", number_of(Kind::keyword), "1");
    CHECK_EQ("kind vocab", number_of(Kind::vocab), "2");
    CHECK_EQ("kind integer", number_of(Kind::integer), "3");
    CHECK_EQ("kind number", number_of(Kind::number), "4");
    CHECK_EQ("kind pine_source", number_of(Kind::pine_source), "5");
    CHECK_EQ("kind symbol", number_of(Kind::symbol), "6");
    CHECK_EQ("kind timeframe", number_of(Kind::timeframe), "7");
    CHECK_EQ("kind string", number_of(Kind::string), "8");
    CHECK_EQ("kind nullable_string", number_of(Kind::nullable_string), "9");
    CHECK_EQ("kind scalar", number_of(Kind::scalar), "10");
    CHECK_EQ("kind boolean", number_of(Kind::boolean), "11");
    CHECK_EQ("type text", number_of(Type::text), "0");
    CHECK_EQ("type integer", number_of(Type::integer), "1");
    CHECK_EQ("type number", number_of(Type::number), "2");
    CHECK_EQ("type boolean", number_of(Type::boolean), "3");
    CHECK_EQ("type null_value", number_of(Type::null_value), "4");

    // Every documented row: its name, class and retryable=false.
    struct DocumentedRow {
        RunFailureCode code;
        const char* name;
        RunFailureClass cls;
    };
    const DocumentedRow documented_rows[] = {
        {Code::window_mode_unsupported, "window_mode_unsupported", RunFailureClass::unsupported},
        {Code::window_request_invalid, "window_request_invalid", RunFailureClass::input},
        {Code::window_range_invalid, "window_range_invalid", RunFailureClass::input},
        {Code::window_preroll_out_of_range, "window_preroll_out_of_range", RunFailureClass::input},
        {Code::window_legacy_flag_conflict, "window_legacy_flag_conflict", RunFailureClass::input},
        {Code::window_calendar_unsupported, "window_calendar_unsupported",
         RunFailureClass::unsupported},
        {Code::window_boundary_unaligned, "window_boundary_unaligned", RunFailureClass::input},
        {Code::window_feed_range_invalid, "window_feed_range_invalid", RunFailureClass::input},
        {Code::window_input_cap_exceeded, "window_input_cap_exceeded", RunFailureClass::input},
        {Code::window_no_observations, "window_no_observations", RunFailureClass::input},
        {Code::window_prestart_state_violation, "window_prestart_state_violation",
         RunFailureClass::engine_fault},
        {Code::window_prestart_fill, "window_prestart_fill", RunFailureClass::engine_fault},
        {Code::window_lineage_mismatch, "window_lineage_mismatch", RunFailureClass::input},
        {Code::window_feed_identity_changed, "window_feed_identity_changed",
         RunFailureClass::input},
        {Code::window_report_mismatch, "window_report_mismatch", RunFailureClass::engine_fault},
        {Code::report_shape_unsupported, "report_shape_unsupported", RunFailureClass::unsupported},
        {Code::report_shape_request_invalid, "report_shape_request_invalid",
         RunFailureClass::input},
        {Code::results_digest_unsupported, "results_digest_unsupported",
         RunFailureClass::unsupported},
        {Code::report_platform_unavailable, "report_platform_unavailable",
         RunFailureClass::engine_fault},
        {Code::report_result_invalid, "report_result_invalid", RunFailureClass::engine_fault},
        {Code::strategy_value_invalid, "strategy_value_invalid", RunFailureClass::strategy},
    };
    for (const DocumentedRow& row : documented_rows) {
        CHECK_EQ(std::string("documented name ") + row.name, code_name(row.code), row.name);
        CHECK_EQ(std::string("documented class of ") + row.name,
                 class_name(pineforge::run_failure_code_class(row.code)), class_name(row.cls));
        CHECK_EQ(std::string("documented retryable of ") + row.name,
                 pineforge::run_failure_code_retryable(row.code) ? "true" : "false", "false");
    }

    // window_mode_unsupported: a required capability; the canonical timeframe and
    // the pre-roll length are optional. The registry does not tie an optional
    // argument to a capability (the trusted wrappers do), so each branch of the
    // contract is shown to be expressible and nothing more.
    wv_expect("chart timeframe", Code::window_mode_unsupported,
              {{"capability", "selected_window_chart_timeframe"}, {"timeframe", "D"}},
              Code::window_mode_unsupported,
              R"({"capability":"selected_window_chart_timeframe","timeframe":"D"})");
    wv_expect("feed timeframe", Code::window_mode_unsupported,
              {{"capability", "selected_window_request_feed_timeframe"}, {"timeframe", "W"}},
              Code::window_mode_unsupported,
              R"({"capability":"selected_window_request_feed_timeframe","timeframe":"W"})");
    wv_expect("incomplete inventory carries no token", Code::window_mode_unsupported,
              {{"capability", "selected_window_request_feed_inventory"}},
              Code::window_mode_unsupported,
              R"({"capability":"selected_window_request_feed_inventory"})");
    wv_expect("pre-roll length", Code::window_mode_unsupported,
              {{"capability", "selected_window_preroll"}, {"requested", std::int64_t{5000}}},
              Code::window_mode_unsupported,
              R"({"capability":"selected_window_preroll","requested":5000})");
    wv_expect("capability missing", Code::window_mode_unsupported,
              {{"timeframe", "D"}}, invariant, "{}");
    wv_expect("capability repeated", Code::window_mode_unsupported,
              {{"capability", "a"}, {"capability", "b"}}, invariant, "{}");
    wv_expect("undeclared argument", Code::window_mode_unsupported,
              {{"capability", "a"}, {"token", "D"}}, invariant, "{}");
    wv_expect("timeframe as an integer", Code::window_mode_unsupported,
              {{"capability", "a"}, {"timeframe", std::int64_t{1}}}, invariant, "{}");
    wv_expect("timeframe as a null", Code::window_mode_unsupported,
              {{"capability", "a"}, {"timeframe", nullptr}}, invariant, "{}");
    wv_expect("requested as text", Code::window_mode_unsupported,
              {{"capability", "a"}, {"requested", "5000"}}, invariant, "{}");
    wv_expect("requested as a boolean", Code::window_mode_unsupported,
              {{"capability", "a"}, {"requested", true}}, invariant, "{}");

    // window_calendar_unsupported: session is a nullable string.
    const char* null_pointer = nullptr;
    wv_expect("session null", Code::window_calendar_unsupported,
              {{"session", nullptr}, {"timezone", "Etc/UTC"}}, Code::window_calendar_unsupported,
              R"({"session":null,"timezone":"Etc/UTC"})");
    wv_expect("session text", Code::window_calendar_unsupported,
              {{"session", "0930-1600"}, {"timezone", "America/New_York"}},
              Code::window_calendar_unsupported,
              R"({"session":"0930-1600","timezone":"America/New_York"})");
    wv_expect("a null const char* variable is still the empty text",
              Code::window_calendar_unsupported,
              {{"session", null_pointer}, {"timezone", "Etc/UTC"}},
              Code::window_calendar_unsupported, R"({"session":"","timezone":"Etc/UTC"})");
    wv_expect("session missing", Code::window_calendar_unsupported,
              {{"timezone", "Etc/UTC"}}, invariant, "{}");
    wv_expect("session as an integer", Code::window_calendar_unsupported,
              {{"session", std::int64_t{0}}, {"timezone", "Etc/UTC"}}, invariant, "{}");
    wv_expect("session as a boolean", Code::window_calendar_unsupported,
              {{"session", false}, {"timezone", "Etc/UTC"}}, invariant, "{}");
    wv_expect("timezone as a null", Code::window_calendar_unsupported,
              {{"session", "x"}, {"timezone", nullptr}}, invariant, "{}");

    // scalar: text, an integer, a finite number, true, false or null; the JSON
    // literals are never strings.
    const std::string shape = R"({"option":"curve_point_budget","value":)";
    wv_expect("scalar true", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", true}},
              Code::report_shape_request_invalid, shape + "true}");
    wv_expect("scalar false", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", false}},
              Code::report_shape_request_invalid, shape + "false}");
    wv_expect("scalar null", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", nullptr}},
              Code::report_shape_request_invalid, shape + "null}");
    wv_expect("scalar integer", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", std::int64_t{2500}}},
              Code::report_shape_request_invalid, shape + "2500}");
    wv_expect("scalar number", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", 1.5}},
              Code::report_shape_request_invalid, shape + "1.5}");
    wv_expect("scalar text", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", "abc"}},
              Code::report_shape_request_invalid, shape + "\"abc\"}");
    wv_expect("scalar text that spells a literal stays text", Code::report_shape_request_invalid,
              {{"option", "report_shape"}, {"value", "true"}}, Code::report_shape_request_invalid,
              R"({"option":"report_shape","value":"true"})");
    wv_expect("scalar NaN", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", nan}}, invariant, "{}");
    wv_expect("scalar infinity", Code::report_shape_request_invalid,
              {{"option", "curve_point_budget"}, {"value", inf}}, invariant, "{}");
    wv_expect("option outside its list", Code::report_shape_request_invalid,
              {{"option", "report_policy"}, {"value", true}}, invariant, "{}");
    wv_expect("option as a boolean", Code::report_shape_request_invalid,
              {{"option", true}, {"value", true}}, invariant, "{}");
    wv_expect("lineage scalars", Code::window_lineage_mismatch,
              {{"actual", false}, {"expected", true}, {"field", "preroll_bars"}},
              Code::window_lineage_mismatch,
              R"({"actual":false,"expected":true,"field":"preroll_bars"})");
    wv_expect("lineage field as a null", Code::window_lineage_mismatch,
              {{"actual", 1}, {"expected", 2}, {"field", nullptr}}, invariant, "{}");

    // integer and number reject the new types; number still takes an integer.
    wv_expect("integer as text", Code::window_range_invalid,
              {{"start_ms", "1"}, {"end_ms", 2}, {"fed_start_ms", 0}}, invariant, "{}");
    wv_expect("integer as a boolean", Code::window_range_invalid,
              {{"start_ms", true}, {"end_ms", 2}, {"fed_start_ms", 0}}, invariant, "{}");
    wv_expect("integer as a null", Code::window_range_invalid,
              {{"start_ms", nullptr}, {"end_ms", 2}, {"fed_start_ms", 0}}, invariant, "{}");
    wv_expect("integer as a number", Code::window_range_invalid,
              {{"start_ms", 1.5}, {"end_ms", 2}, {"fed_start_ms", 0}}, invariant, "{}");
    wv_expect("range", Code::window_range_invalid,
              {{"start_ms", std::int64_t{1}}, {"end_ms", std::int64_t{2}},
               {"fed_start_ms", std::int64_t{0}}},
              Code::window_range_invalid, R"({"end_ms":2,"fed_start_ms":0,"start_ms":1})");
    wv_expect("number as an integer", Code::window_prestart_state_violation,
              {{"position_size", 3}, {"resting_orders", 0}, {"time_ms", 5}},
              Code::window_prestart_state_violation,
              R"({"position_size":3,"resting_orders":0,"time_ms":5})");
    wv_expect("number as a double", Code::window_prestart_state_violation,
              {{"position_size", 2.5}, {"resting_orders", 0}, {"time_ms", 5}},
              Code::window_prestart_state_violation,
              R"({"position_size":2.5,"resting_orders":0,"time_ms":5})");
    wv_expect("number NaN", Code::window_prestart_state_violation,
              {{"position_size", nan}, {"resting_orders", 0}, {"time_ms", 5}}, invariant, "{}");
    wv_expect("number infinity", Code::window_prestart_state_violation,
              {{"position_size", -inf}, {"resting_orders", 0}, {"time_ms", 5}}, invariant, "{}");
    wv_expect("number as a boolean", Code::window_prestart_state_violation,
              {{"position_size", true}, {"resting_orders", 0}, {"time_ms", 5}}, invariant, "{}");
    wv_expect("number as a null", Code::window_prestart_state_violation,
              {{"position_size", nullptr}, {"resting_orders", 0}, {"time_ms", 5}}, invariant, "{}");
    wv_expect("number as text", Code::window_prestart_state_violation,
              {{"position_size", "3"}, {"resting_orders", 0}, {"time_ms", 5}}, invariant, "{}");

    // Dotted vocab values are exact; the digests are plain strings.
    for (const char* field : {"counts.window_input_bars", "counts.window_script_bars",
                              "metering.billable_input_bars"}) {
        wv_expect(std::string("report field ") + field, Code::window_report_mismatch,
                  {{"field", field}, {"expected", std::int64_t{10}}, {"actual", std::int64_t{9}}},
                  Code::window_report_mismatch,
                  std::string(R"({"actual":9,"expected":10,"field":")") + field + "\"}");
    }
    wv_expect("report field outside its list", Code::window_report_mismatch,
              {{"field", "counts.window_other"}, {"expected", 1}, {"actual", 1}}, invariant, "{}");
    wv_expect("feed digests", Code::window_feed_identity_changed,
              {{"feed_id", "primary"}, {"expected_sha256", std::string(64, 'a')},
               {"actual_sha256", std::string(64, 'b')}},
              Code::window_feed_identity_changed,
              std::string(R"({"actual_sha256":")") + std::string(64, 'b')
                  + R"(","expected_sha256":")" + std::string(64, 'a')
                  + R"(","feed_id":"primary"})");
    wv_expect("feed digest as an integer", Code::window_feed_identity_changed,
              {{"feed_id", "primary"}, {"expected_sha256", 1}, {"actual_sha256", "b"}},
              invariant, "{}");

    // Old kinds and codes keep their bytes, and a string keeps the old escaping
    // and replacement of invalid UTF-8.
    wv_expect("old integer and vocab", Code::pine_runtime_limit,
              {{"limit", "map_pairs"}, {"max", std::int64_t{100000}}}, Code::pine_runtime_limit,
              R"({"limit":"map_pairs","max":100000})");
    wv_expect("old integer rejects a boolean", Code::pine_runtime_limit,
              {{"limit", "map_pairs"}, {"max", true}}, invariant, "{}");
    wv_expect("old integer rejects a null", Code::pine_runtime_limit,
              {{"limit", "map_pairs"}, {"max", nullptr}}, invariant, "{}");
    wv_expect("old identifier", Code::pine_invalid_argument,
              {{"function", "ta.sma"}, {"rule", "must_be_positive"}}, Code::pine_invalid_argument,
              R"({"function":"ta.sma","rule":"must_be_positive"})");
    wv_expect("old identifier rejects a boolean", Code::pine_invalid_argument,
              {{"function", true}, {"rule", "must_be_positive"}}, invariant, "{}");
    wv_expect("old vocab rejects a null", Code::pine_invalid_argument,
              {{"rule", nullptr}}, invariant, "{}");
    wv_expect("old optional and required", Code::chart_bars_rejected,
              {{"reason", "not_finite"}, {"index", std::int64_t{3}}, {"field", "close"}},
              Code::chart_bars_rejected, R"({"field":"close","index":3,"reason":"not_finite"})");
    const std::string messy = std::string("a\"b\n") + "\xFF";
    wv_expect("string escaping and U+FFFD", Code::window_legacy_flag_conflict,
              {{"option", messy}}, Code::window_legacy_flag_conflict,
              std::string("{\"option\":\"a\\\"b\\u000a") + "\xEF\xBF\xBD" + "\"}");
}

// ---------------------------------------------------------------------------
// The three codes the documented contract adds to its base table:
// report_post_execution_failed, engine_command_value_invalid and
// window_pruner_unsupported. Each one's documented class, retryable
// flag, since, English and arguments are written out here and held to the
// registry and to the catalog file; every closed list is walked value by
// value, a value outside it is refused, and the bytes of the canonical
// arguments are pinned. This holds the catalog and the registry only: it says
// nothing about whether any source path raises these codes.

struct ChainArg {
    std::string name;
    std::string kind;
    std::vector<std::string> values;  // the closed list of a vocab arg
};

struct ChainCode {
    RunFailureCode code;
    std::string name;
    std::string cls;
    std::string english;
    std::vector<ChainArg> args;  // in catalog order (sorted by name), all required
};

std::string join_values(const std::vector<std::string>& items) {
    std::string out;
    for (const std::string& item : items) out += (out.empty() ? "" : ",") + item;
    return out;
}

void chain_vocabulary_rows() {
    using Code = RunFailureCode;
    const Code invariant = Code::engine_invariant;
    const std::vector<std::string> phases = {"result_assembly", "results_digest",
                                             "serialization"};
    const std::vector<std::string> post_reasons = {"deadline", "exception", "io", "resource"};
    const std::vector<std::string> value_reasons = {"nonfinite", "invalid_unicode",
                                                    "numeric_overflow"};
    const std::vector<std::string> stages = {"sizing", "margin", "fee", "slippage",
                                             "relative_price", "risk", "settlement"};
    const std::vector<ChainCode> chain = {
        {Code::report_post_execution_failed, "report_post_execution_failed", "engine_fault",
         "The engine could not finish producing the result after strategy execution completed.",
         {{"phase", "vocab", phases}, {"reason", "vocab", post_reasons}}},
        {Code::engine_command_value_invalid, "engine_command_value_invalid", "engine_fault",
         "The engine derived an invalid execution value.",
         {{"field", "string", {}}, {"reason", "vocab", value_reasons},
          {"stage", "vocab", stages}}},
        {Code::window_pruner_unsupported, "window_pruner_unsupported", "unsupported",
         "The selected window cannot be combined with this trial pruner.",
         {{"pruner", "string", {}}}},
    };

    // The registry: the name, the class and retryable=false.
    for (const ChainCode& row : chain) {
        CHECK_EQ("chain name " + row.name, code_name(row.code), row.name);
        CHECK_EQ("chain class of " + row.name,
                 class_name(pineforge::run_failure_code_class(row.code)), row.cls);
        CHECK_EQ("chain retryable of " + row.name,
                 pineforge::run_failure_code_retryable(row.code) ? "true" : "false", "false");
    }

    // The catalog file: the same class, retryable=false, since 1.5.0, the one
    // fixed English and the arguments with their kinds and closed lists.
    std::ifstream in(PINEFORGE_RUN_FAILURE_CATALOG, std::ios::binary);
    CHECK_EQ("chain: catalog readable", in ? "open" : "missing", "open");
    if (in) {
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        Json catalog;
        bool parsed = true;
        try {
            catalog = JsonReader(text).document();
        } catch (const std::exception& error) {
            parsed = false;
            CHECK_EQ("chain: catalog parses", error.what(), "");
        }
        const Json* codes = parsed ? catalog.find("codes") : nullptr;
        for (const ChainCode& row : chain) {
            const std::string at = "chain catalog " + row.name + ": ";
            const Json* entry = codes != nullptr ? codes->find(row.name) : nullptr;
            CHECK_EQ(at + "present", entry != nullptr ? "present" : "absent", "present");
            if (entry == nullptr) continue;
            const Json* cls = entry->find("class");
            const Json* retryable = entry->find("retryable");
            const Json* since = entry->find("since");
            const Json* english = entry->find("english");
            const Json* args = entry->find("args");
            CHECK_EQ(at + "class", cls ? cls->string : "", row.cls);
            const bool never_retry = retryable != nullptr
                                     && retryable->kind == Json::Kind::boolean
                                     && !retryable->boolean;
            CHECK_EQ(at + "retryable false", never_retry ? "false" : "not false", "false");
            CHECK_EQ(at + "since", since ? since->string : "", "1.5.0");
            CHECK_EQ(at + "one English template",
                     std::to_string(english ? english->array.size() : std::size_t{0}), "1");
            CHECK_EQ(at + "English",
                     english && !english->array.empty() ? english->array.front().string : "",
                     row.english);
            const std::size_t arg_count = args ? args->object.size() : std::size_t{0};
            CHECK_EQ(at + "argument count", std::to_string(arg_count),
                     std::to_string(row.args.size()));
            if (args == nullptr || arg_count != row.args.size()) continue;
            for (std::size_t i = 0; i < row.args.size(); ++i) {
                const ChainArg& want = row.args[i];
                const std::string& got_name = args->object[i].first;
                const Json& arg = args->object[i].second;
                CHECK_EQ(at + "argument " + std::to_string(i), got_name, want.name);
                const Json* kind = arg.find("kind");
                const Json* values = arg.find("values");
                std::vector<std::string> got_values;
                if (values != nullptr) {
                    for (const Json& value : values->array) got_values.push_back(value.string);
                }
                CHECK_EQ(at + want.name + " kind", kind ? kind->string : "", want.kind);
                CHECK_EQ(at + want.name + " is required",
                         arg.find("optional") == nullptr ? "required" : "optional", "required");
                CHECK_EQ(at + want.name + " closed list", join_values(got_values),
                         join_values(want.values));
            }
        }
    }

    // report_post_execution_failed: every phase with every reason is accepted,
    // raised in the reverse of key order; the bytes are the canonical JSON.
    for (const std::string& phase : phases) {
        for (const std::string& reason : post_reasons) {
            wv_expect("post-execution " + phase + "/" + reason,
                      Code::report_post_execution_failed,
                      {{"reason", reason}, {"phase", phase}}, Code::report_post_execution_failed,
                      R"({"phase":")" + phase + R"(","reason":")" + reason + R"("})");
        }
    }
    wv_expect("post-execution phase outside its list", Code::report_post_execution_failed,
              {{"phase", "completed"}, {"reason", "deadline"}}, invariant, "{}");
    wv_expect("post-execution phase of the wire's logical phases but not of this list",
              Code::report_post_execution_failed, {{"phase", "execution"}, {"reason", "io"}},
              invariant, "{}");
    wv_expect("post-execution phase in upper case", Code::report_post_execution_failed,
              {{"phase", "Serialization"}, {"reason", "io"}}, invariant, "{}");
    wv_expect("post-execution reason outside its list", Code::report_post_execution_failed,
              {{"phase", "serialization"}, {"reason", "timeout"}}, invariant, "{}");
    wv_expect("post-execution reason of the other code's list", Code::report_post_execution_failed,
              {{"phase", "serialization"}, {"reason", "nonfinite"}}, invariant, "{}");
    wv_expect("post-execution phase as an integer", Code::report_post_execution_failed,
              {{"phase", std::int64_t{1}}, {"reason", "io"}}, invariant, "{}");
    wv_expect("post-execution reason as a null", Code::report_post_execution_failed,
              {{"phase", "serialization"}, {"reason", nullptr}}, invariant, "{}");
    wv_expect("post-execution reason as a boolean", Code::report_post_execution_failed,
              {{"phase", "serialization"}, {"reason", true}}, invariant, "{}");
    wv_expect("post-execution without a phase", Code::report_post_execution_failed,
              {{"reason", "io"}}, invariant, "{}");
    wv_expect("post-execution without a reason", Code::report_post_execution_failed,
              {{"phase", "serialization"}}, invariant, "{}");
    wv_expect("post-execution without arguments", Code::report_post_execution_failed, {},
              invariant, "{}");
    wv_expect("post-execution phase repeated", Code::report_post_execution_failed,
              {{"phase", "serialization"}, {"phase", "results_digest"}, {"reason", "io"}},
              invariant, "{}");
    wv_expect("post-execution undeclared argument", Code::report_post_execution_failed,
              {{"phase", "serialization"}, {"reason", "io"}, {"detail", "x"}}, invariant, "{}");

    // engine_command_value_invalid: every stage with every reason, and a free
    // text field.
    for (const std::string& stage : stages) {
        for (const std::string& reason : value_reasons) {
            wv_expect("command value " + stage + "/" + reason, Code::engine_command_value_invalid,
                      {{"stage", stage}, {"reason", reason}, {"field", "quantity"}},
                      Code::engine_command_value_invalid,
                      R"({"field":"quantity","reason":")" + reason + R"(","stage":")" + stage
                          + R"("})");
        }
    }
    wv_expect("command value field is free text", Code::engine_command_value_invalid,
              {{"field", "qty\"x"}, {"reason", "nonfinite"}, {"stage", "fee"}},
              Code::engine_command_value_invalid,
              R"({"field":"qty\"x","reason":"nonfinite","stage":"fee"})");
    wv_expect("command value stage outside its list", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"reason", "nonfinite"}, {"stage", "settle"}}, invariant,
              "{}");
    wv_expect("command value stage taken from the reason list", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"reason", "nonfinite"}, {"stage", "nonfinite"}}, invariant,
              "{}");
    wv_expect("command value stage in upper case", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"reason", "nonfinite"}, {"stage", "Sizing"}}, invariant,
              "{}");
    wv_expect("command value reason outside its list", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"reason", "overflow"}, {"stage", "sizing"}}, invariant,
              "{}");
    wv_expect("command value reason of the post-execution list", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"reason", "deadline"}, {"stage", "sizing"}}, invariant,
              "{}");
    wv_expect("command value field as an integer", Code::engine_command_value_invalid,
              {{"field", std::int64_t{1}}, {"reason", "nonfinite"}, {"stage", "sizing"}},
              invariant, "{}");
    wv_expect("command value field as a null", Code::engine_command_value_invalid,
              {{"field", nullptr}, {"reason", "nonfinite"}, {"stage", "sizing"}}, invariant, "{}");
    wv_expect("command value field as a boolean", Code::engine_command_value_invalid,
              {{"field", false}, {"reason", "nonfinite"}, {"stage", "sizing"}}, invariant, "{}");
    wv_expect("command value without a stage", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"reason", "nonfinite"}}, invariant, "{}");
    wv_expect("command value without a reason", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"stage", "sizing"}}, invariant, "{}");
    wv_expect("command value without a field", Code::engine_command_value_invalid,
              {{"reason", "nonfinite"}, {"stage", "sizing"}}, invariant, "{}");
    wv_expect("command value undeclared argument", Code::engine_command_value_invalid,
              {{"field", "quantity"}, {"reason", "nonfinite"}, {"stage", "sizing"},
               {"phase", "serialization"}},
              invariant, "{}");

    // window_pruner_unsupported: one string, the pruner as the caller sent it.
    wv_expect("pruner median", Code::window_pruner_unsupported, {{"pruner", "median"}},
              Code::window_pruner_unsupported, R"({"pruner":"median"})");
    wv_expect("pruner halving", Code::window_pruner_unsupported, {{"pruner", "halving"}},
              Code::window_pruner_unsupported, R"({"pruner":"halving"})");
    wv_expect("pruner name as the caller sent it", Code::window_pruner_unsupported,
              {{"pruner", "Hyper\"band"}}, Code::window_pruner_unsupported,
              R"({"pruner":"Hyper\"band"})");
    wv_expect("pruner as an integer", Code::window_pruner_unsupported,
              {{"pruner", std::int64_t{1}}}, invariant, "{}");
    wv_expect("pruner as a number", Code::window_pruner_unsupported, {{"pruner", 1.5}}, invariant,
              "{}");
    wv_expect("pruner as a null", Code::window_pruner_unsupported, {{"pruner", nullptr}}, invariant,
              "{}");
    wv_expect("pruner as a boolean", Code::window_pruner_unsupported, {{"pruner", true}}, invariant,
              "{}");
    wv_expect("pruner missing", Code::window_pruner_unsupported, {}, invariant, "{}");
    wv_expect("pruner repeated", Code::window_pruner_unsupported,
              {{"pruner", "median"}, {"pruner", "halving"}}, invariant, "{}");
    wv_expect("pruner undeclared argument", Code::window_pruner_unsupported,
              {{"pruner", "median"}, {"capability", "x"}}, invariant, "{}");
}

// The hosted report-channel contract, independent of the catalog and generator.
// These are registry-only calls: no strategy or harness starts emitting a code.
void report_channel_vocabulary_rows() {
    using Code = RunFailureCode;
    const struct {
        Code code;
        const char* name;
        RunFailureClass cls;
        std::vector<ArgSpec> args;
    } rows[] = {
        {Code::diagnostic_budget_exceeded, "diagnostic_budget_exceeded",
         RunFailureClass::resource,
         {{"cap_bytes", "integer", false, {}},
          {"requested_bytes", "integer", false, {}},
          {"used_bytes", "integer", false, {}}}},
        {Code::report_budget_exceeded, "report_budget_exceeded", RunFailureClass::resource,
         {{"cap_bytes", "integer", false, {}},
          {"channel", "vocab", false, {"json", "aggregate"}},
          {"requested_bytes", "integer", false, {}},
          {"used_bytes", "integer", false, {}}}},
        {Code::report_channel_failed, "report_channel_failed", RunFailureClass::resource,
         {{"channel", "vocab", false, {"report", "sink", "candidate", "diagnostic", "status"}},
          {"reason", "vocab", false, {"setup", "io", "peer_closed", "deadline", "protocol"}}}},
        {Code::run_deadline_exceeded, "run_deadline_exceeded", RunFailureClass::resource,
         {{"stage", "vocab", false, {"prepare", "compile", "run", "finalize", "publish"}}}},
        {Code::run_isolation_unavailable, "run_isolation_unavailable", RunFailureClass::unsupported,
         {{"reason", "vocab", false, {"platform", "policy", "descriptor"}}}},
        {Code::run_process_refused, "run_process_refused", RunFailureClass::resource,
         {{"operation", "vocab", false, {"fork", "vfork", "clone", "clone3"}}}},
        {Code::run_producer_failed, "run_producer_failed", RunFailureClass::resource,
         {{"exit_status", "integer", true, {}},
          {"reason", "vocab", false, {"exit", "signal", "claim"}},
          {"signal", "integer", true, {}}}},
    };
    // expectation corrected: 89 -> 90 for currency_conversion_rate_unavailable
    // (1.13.0), then 90 -> 91 for max_unfilled_orders_exceeded.
    CHECK_EQ("report-channel registry count including none",
             std::to_string(pineforge::kRunFailureCodeCount), "91");
    for (const auto& row : rows) {
        const std::string at = std::string("report-channel ") + row.name;
        CHECK_EQ(at + " name", code_name(row.code), row.name);
        CHECK(pineforge::run_failure_code_class(row.code) == row.cls);
        CHECK(!pineforge::run_failure_code_retryable(row.code));
        // Required/optional presence, kinds, every closed-list member, values
        // outside each list, duplicate/unknown args and canonical JSON, all
        // against the contract literals above rather than catalog-derived data.
        check_code_arg_specs(row.code, row.name, row.args);
    }

    for (const char* channel : {"json", "aggregate"}) {
        wv_expect(std::string("report overflow ") + channel, Code::report_budget_exceeded,
                  {{"used_bytes", 4096}, {"requested_bytes", 1}, {"channel", channel},
                   {"cap_bytes", 4096}},
                  Code::report_budget_exceeded,
                  std::string(R"({"cap_bytes":4096,"channel":")") + channel
                      + R"(","requested_bytes":1,"used_bytes":4096})");
    }
    wv_expect("diagnostic overflow", Code::diagnostic_budget_exceeded,
              {{"used_bytes", 4096}, {"requested_bytes", 1}, {"cap_bytes", 4096}},
              Code::diagnostic_budget_exceeded,
              R"({"cap_bytes":4096,"requested_bytes":1,"used_bytes":4096})");
    wv_expect("report admission size", Code::report_budget_exceeded,
              {{"channel", "aggregate"}, {"cap_bytes", 4096}, {"used_bytes", 0},
               {"requested_bytes", std::numeric_limits<std::int64_t>::max()}},
              Code::report_budget_exceeded,
              R"({"cap_bytes":4096,"channel":"aggregate","requested_bytes":9223372036854775807,"used_bytes":0})");
    for (const char* channel : {"report", "sink", "candidate", "diagnostic", "status"}) {
        for (const char* reason : {"setup", "io", "peer_closed", "deadline", "protocol"}) {
            wv_expect(std::string("report transport ") + channel + "/" + reason,
                      Code::report_channel_failed, {{"reason", reason}, {"channel", channel}},
                      Code::report_channel_failed,
                      std::string(R"({"channel":")") + channel + R"(","reason":")" + reason
                          + R"("})");
        }
    }
    // The two integer witnesses are independently optional for every reason.
    for (const char* reason : {"exit", "signal", "claim"}) {
        const std::string at = std::string("producer ") + reason;
        wv_expect(at, Code::run_producer_failed, {{"reason", reason}}, Code::run_producer_failed,
                  std::string(R"({"reason":")") + reason + R"("})");
        wv_expect(at + " with exit", Code::run_producer_failed,
                  {{"reason", reason}, {"exit_status", 7}}, Code::run_producer_failed,
                  std::string(R"({"exit_status":7,"reason":")") + reason + R"("})");
        wv_expect(at + " with signal", Code::run_producer_failed,
                  {{"signal", 9}, {"reason", reason}}, Code::run_producer_failed,
                  std::string(R"({"reason":")") + reason + R"(","signal":9})");
        wv_expect(at + " with both", Code::run_producer_failed,
                  {{"signal", 9}, {"reason", reason}, {"exit_status", 7}}, Code::run_producer_failed,
                  std::string(R"({"exit_status":7,"reason":")") + reason + R"(","signal":9})");
    }
}

// Runtime history errors preserve their typed catches, fields and old English.
// These are constructor/wire boundary fixtures, not allocations of huge sizes;
// test_runtime_context separately causes refusals with real owned storage.
class RuntimeFailureHost final : public pineforge::NativeStrategyHost {
public:
    std::exception_ptr cause;
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {
        std::rethrow_exception(cause);
    }
};

void runtime_native_failure(const std::exception_ptr& cause, const char* code,
                            const std::string& args, const std::string& text) {
    RuntimeFailureHost host;
    host.cause = cause;
    CHECK(host.configure_native(rfc::native_spec("rfc-runtime-failure")).status
          == pineforge::NativeSetupStatus::Applied);
    const auto bars = rfc::native_bars();
    host.run(bars.data(), static_cast<int>(bars.size()));
    expect_row(code, observe(rfc::as_handle(host)), {code, args.c_str(), text.c_str(), 1, -1});
}

void runtime_typed_failure_rows() {
    const auto max = std::numeric_limits<std::uint64_t>::max();
    const struct {
        std::uint64_t configured, used, needed;
        const char* json;
    } budgets[] = {
        {0, 0, 1, R"({"configured":"0","needed":"1","used":"0"})"},
        {37, 31, 7, R"({"configured":"37","needed":"7","used":"31"})"},
        {9007199254740993ULL, 9007199254740991ULL, 3,
         R"({"configured":"9007199254740993","needed":"3","used":"9007199254740991"})"},
        {max - 1, max, 0,
         R"({"configured":"18446744073709551614","needed":"0","used":"18446744073709551615"})"},
        {max - 1, 0, max,
         R"({"configured":"18446744073709551614","needed":"18446744073709551615","used":"0"})"},
        {max, max - 2, 3,
         R"({"configured":"18446744073709551615","needed":"3","used":"18446744073709551613"})"},
    };
    for (const auto& row : budgets) {
        RunFailureValue retained;
        std::exception_ptr cause;
        const auto text = "runtime_history_budget_exhausted: configured="
            + std::to_string(row.configured) + " used=" + std::to_string(row.used)
            + " needed=" + std::to_string(row.needed);
        try {
            throw pineforge::RuntimeHistoryBudgetExhausted(row.configured, row.used, row.needed);
        } catch (const pineforge::RuntimeHistoryBudgetExhausted& error) {
            CHECK(error.configured == row.configured && error.used == row.used
                  && error.needed == row.needed);
            const std::runtime_error& base = error;
            CHECK(dynamic_cast<const pineforge::RunFailureInfo*>(&base) != nullptr);
            retained = pineforge::classify_run_failure(base);
            CHECK_EQ("budget typed code", code_name(retained.code), "runtime_history_budget_exhausted");
            CHECK_EQ("budget unchanged English", error.what(), text);
            cause = std::current_exception();
        }
        CHECK(cause != nullptr);
        CHECK_EQ("budget exact uint64 JSON", args_json(retained), row.json);
        if (cause) runtime_native_failure(cause, "runtime_history_budget_exhausted", row.json, text);
        cause = nullptr; // The independently owned JSON must outlive the exception and host.
        CHECK_EQ("budget owned args after destruction", args_json(retained), row.json);
    }

    const struct {
        std::uint64_t metadata, payload, backing, flags;
        bool overflow;
        const char* json;
    } observations[] = {
        {19, 97, 521, 1, false,
         R"({"backing_bytes_lower_bound":"521","overflow":false,"resident_metadata_bytes_lower_bound":"19","resident_payload_bytes_lower_bound":"97","unsupported_flags":"1"})"},
        {9007199254740993ULL, 31, 9007199254740995ULL, 9223372036854775808ULL, false,
         R"({"backing_bytes_lower_bound":"9007199254740995","overflow":false,"resident_metadata_bytes_lower_bound":"9007199254740993","resident_payload_bytes_lower_bound":"31","unsupported_flags":"9223372036854775808"})"},
        {max, 0, 0, max, false,
         R"({"backing_bytes_lower_bound":"0","overflow":false,"resident_metadata_bytes_lower_bound":"18446744073709551615","resident_payload_bytes_lower_bound":"0","unsupported_flags":"18446744073709551615"})"},
        {7, max, 1, 0, true,
         R"({"backing_bytes_lower_bound":"1","overflow":true,"resident_metadata_bytes_lower_bound":"7","resident_payload_bytes_lower_bound":"18446744073709551615","unsupported_flags":"0"})"},
    };
    for (const auto& row : observations) {
        pineforge::OwnedStorageUsage usage;
        usage.resident_metadata_bytes = row.metadata;
        usage.resident_payload_bytes = row.payload;
        usage.backing_bytes = row.backing;
        usage.unsupported = row.flags;
        usage.overflow = row.overflow;
        usage.logical_payload_bytes = 13;
        usage.workspace_bytes = 17;
        usage.observer_workspace_bytes = 23;
        RunFailureValue retained;
        std::exception_ptr cause;
        const std::string text = "runtime context owned storage observation is incomplete";
        try {
            throw pineforge::RuntimeStorageObservationIncomplete(usage);
        } catch (const pineforge::RuntimeStorageObservationIncomplete& error) {
            CHECK(!error.observation.complete());
            CHECK(error.observation.storage_bytes() == max);
            CHECK(error.observation.resident_metadata_bytes == row.metadata);
            CHECK(error.observation.resident_payload_bytes == row.payload);
            CHECK(error.observation.backing_bytes == row.backing);
            CHECK(error.observation.unsupported == row.flags);
            CHECK(error.observation.overflow == row.overflow);
            CHECK(error.observation.logical_payload_bytes == 13);
            CHECK(error.observation.workspace_bytes == 17);
            CHECK(error.observation.observer_workspace_bytes == 23);
            const std::runtime_error& base = error;
            CHECK(dynamic_cast<const pineforge::RunFailureInfo*>(&base) != nullptr);
            retained = pineforge::classify_run_failure(base);
            CHECK_EQ("observation typed code", code_name(retained.code),
                     "runtime_storage_observation_incomplete");
            CHECK_EQ("observation unchanged English", error.what(), text);
            cause = std::current_exception();
        }
        CHECK(cause != nullptr);
        CHECK_EQ("observation exact lower bounds JSON", args_json(retained), row.json);
        if (cause) runtime_native_failure(
            cause, "runtime_storage_observation_incomplete", row.json, text);
        cause = nullptr;
        CHECK_EQ("observation owned args after destruction", args_json(retained), row.json);
    }
    CHECK_EQ("bad_alloc fallback unchanged",
             code_name(pineforge::classify_run_failure(std::bad_alloc()).code), "out_of_memory");
    CHECK_EQ("logic fallback unchanged",
             code_name(pineforge::classify_run_failure(std::logic_error("invariant")).code),
             "engine_invariant");
    CHECK_EQ("English cannot forge a typed budget failure",
             code_name(pineforge::classify_run_failure(
                 std::runtime_error("runtime_history_budget_exhausted: configured=0 used=0 needed=1"))
                 .code), "engine_unclassified_error");
}

void runtime_decimal_argument_rows() {
    const std::pair<RunFailureCode, RunFailureArgs> cases[] = {
        {RunFailureCode::runtime_history_budget_exhausted,
         {{"configured", "9007199254740993"}, {"needed", "18446744073709551615"}, {"used", "0"}}},
        {RunFailureCode::runtime_storage_observation_incomplete,
         {{"backing_bytes_lower_bound", "18446744073709551615"}, {"overflow", true},
          {"resident_metadata_bytes_lower_bound", "0"},
          {"resident_payload_bytes_lower_bound", "9007199254740993"},
          {"unsupported_flags", "9223372036854775808"}}},
    };
    const std::string invalid[] = {
        "", "00", "01", "-1", "+1", " 1", "1 ", "1.0", "1e3", "nan",
        "18446744073709551616", std::string("1\0", 2)
    };
    for (const auto& row : cases) {
        const auto code = row.first;
        const auto& args = row.second;
        CHECK(pineforge::make_run_failure(code, args).code == code);
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (args[i].type != RunFailureArg::Type::text) continue;
            for (const auto& bad : invalid) {
                auto changed = args;
                changed[i] = RunFailureArg(args[i].name, bad);
                const auto value = pineforge::make_run_failure(code, changed);
                CHECK(value.code == RunFailureCode::engine_invariant);
                CHECK_EQ("invalid decimal has no args", args_json(value), "{}");
            }
        }
    }
    for (const char* total : {"storage_bytes", "total", "configured", "used", "needed"}) {
        auto changed = cases[1].second;
        changed.emplace_back(total, "18446744073709551615");
        CHECK(pineforge::make_run_failure(cases[1].first, changed).code
              == RunFailureCode::engine_invariant);
    }
    // The separate host quota still has its existing 2^53-1 integer domain.
    RunFailureArgs quota{
        {"artifact", "spool"}, {"limit", 9007199254740991LL}, {"peak", 7},
        {"requested", 1}, {"resource", "scratch_bytes"}, {"stage", "execution"}, {"used", 7}
    };
    CHECK(pineforge::make_run_failure(RunFailureCode::run_resource_quota_exceeded, quota).code
          == RunFailureCode::run_resource_quota_exceeded);
    quota[1] = RunFailureArg("limit", 9007199254740992LL);
    CHECK(pineforge::make_run_failure(RunFailureCode::run_resource_quota_exceeded, quota).code
          == RunFailureCode::engine_invariant);
}

void registry_rows() {
    std::ifstream in(PINEFORGE_RUN_FAILURE_CATALOG, std::ios::binary);
    CHECK_EQ("catalog readable", in ? "open" : "missing", "open");
    if (!in) return;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Json catalog;
    try {
        catalog = JsonReader(text).document();
    } catch (const std::exception& error) {
        CHECK_EQ("catalog parses", error.what(), "");
        return;
    }
    const Json* schema = catalog.find("schema");
    CHECK_EQ("catalog schema", schema ? schema->string : "",
             "pineforge-run-failure-catalog/v1");
    const Json* codes = catalog.find("codes");
    CHECK(codes != nullptr && codes->kind == Json::Kind::object);
    if (codes == nullptr) return;

    // The catalog is alphabetical; enum values preserve the released numeric
    // ABI. Every catalog name must round-trip through exactly one stable code.
    CHECK_EQ("code count", std::to_string(pineforge::kRunFailureCodeCount),
             std::to_string(codes->object.size() + 1));
    CHECK_EQ("none has no name", code_name(RunFailureCode::none), "");
    CHECK_EQ("past the last code has no name",
             code_name(static_cast<RunFailureCode>(pineforge::kRunFailureCodeCount)), "");
    std::map<std::string, RunFailureCode> by_name;
    for (std::uint16_t i = 1; i < pineforge::kRunFailureCodeCount; ++i) {
        const auto code = static_cast<RunFailureCode>(i);
        const bool unique = by_name.emplace(code_name(code), code).second;
        CHECK_EQ("code name unique: " + code_name(code), unique ? "unique" : "repeated",
                 "unique");
    }
    for (const auto& [name, entry] : codes->object) {
        const auto found = by_name.find(name);
        CHECK_EQ("name round trip: " + name,
                 found == by_name.end() ? "" : code_name(found->second), name);
        const auto code = found == by_name.end() ? RunFailureCode::none : found->second;
        CHECK_EQ("catalog name", code_name(code), name);
        const Json* cls = entry.find("class");
        const Json* retryable = entry.find("retryable");
        CHECK_EQ("class of " + name, class_name(pineforge::run_failure_code_class(code)),
                 cls ? cls->string : "");
        CHECK_EQ("retryable of " + name,
                 pineforge::run_failure_code_retryable(code) ? "true" : "false",
                 retryable && retryable->boolean ? "true" : "false");
        if (name == "runtime_history_budget_exhausted"
            || name == "runtime_storage_observation_incomplete") {
            const auto expected_class = name == "runtime_history_budget_exhausted"
                ? RunFailureClass::resource : RunFailureClass::unsupported;
            const Json* since = entry.find("since");
            CHECK_EQ("runtime catalog since", since ? since->string : "", "1.11.0");
            CHECK(pineforge::run_failure_code_class(code) == expected_class);
            CHECK(!pineforge::run_failure_code_retryable(code));
            const Json* args = entry.find("args");
            const std::vector<std::string> names = name == "runtime_history_budget_exhausted"
                ? std::vector<std::string>{"configured", "needed", "used"}
                : std::vector<std::string>{"backing_bytes_lower_bound", "overflow",
                    "resident_metadata_bytes_lower_bound", "resident_payload_bytes_lower_bound",
                    "unsupported_flags"};
            CHECK(args && args->kind == Json::Kind::object);
            CHECK(args && args->object.size() == names.size());
            for (const auto& arg_name : names) {
                const Json* arg = args ? args->find(arg_name) : nullptr;
                const Json* kind = arg ? arg->find("kind") : nullptr;
                CHECK_EQ("runtime catalog kind " + arg_name, kind ? kind->string : "",
                         arg_name == "overflow" ? "boolean" : "string");
                CHECK(arg && arg->find("optional") == nullptr);
            }
        }
        check_code_args(code, name, entry.find("args"));
    }
    // No code, an unknown code: engine_invariant, never a code of their own.
    CHECK_EQ("make none", code_name(pineforge::make_run_failure(RunFailureCode::none, {}).code),
             "engine_invariant");
    CHECK_EQ("make unknown",
             code_name(pineforge::make_run_failure(
                 static_cast<RunFailureCode>(pineforge::kRunFailureCodeCount), {}).code),
             "engine_invariant");
    std::printf("registry: %zu catalog codes checked against the library\n",
                codes->object.size());
}

}  // namespace

int main() {
    const auto minute = rfc::make_bars(60, 60000);
    const auto five = rfc::make_bars(60, 300000);
    forged_runtime_error_rows(minute);
    calc_on_order_fills_rows(minute);
    refused_begin_rows(minute);
    preparation_rows(five);
    matrix_rows(minute);
    helper_stop_rows(minute);
    helper_contract_rows();
    record_lifecycle_rows(minute);
    latched_setting_rows(minute);
    uncoded_writer_rows();
    coded_setter_rows(minute);
    coded_latched_setting_rows(minute);
    native_host_rows();
    recorded_failure_rows();
    native_module_rows();
    stream_refusal_rows(minute);
    run_spec_field_rows();
    registry_rows();
    window_vocabulary_rows();
    chain_vocabulary_rows();
    report_channel_vocabulary_rows();
    runtime_typed_failure_rows();
    runtime_decimal_argument_rows();
    std::printf("test_run_failure_codes: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
