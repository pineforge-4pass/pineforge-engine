#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/execution_consumer.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using pineforge::live::Json;

constexpr std::int64_t start_ms = INT64_C(1704067200000);
constexpr std::int64_t hour_ms = INT64_C(3600000);

// Shared with the request_timeframe_not_multiple end-to-end run_json row:
// its fixture returns this exact array before the runner parses it.
constexpr const char* single_warning =
    "[{\"args\":{\"input_tf\":\"60\",\"requested_tf\":\"75\",\"sec_id\":0},"
    "\"code\":\"request_timeframe_not_multiple\"}]";

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

[[maybe_unused]] pf_strategy_t handle(BacktestEngine& host) { return &host; }

struct Warnings {
    bool carrier = false;
    std::string text = "[]";
    std::vector<Json> elements;
};

Warnings warnings(BacktestEngine& host) {
    Warnings result;
    const int status = host.last_run_status();
    const std::string failure_text = host.last_error();
    const std::string failure_code = run_failure_code_of(host);
    const std::string failure_args = run_failure_args_of(host);
#ifdef PINEFORGE_HAS_RUN_WARNINGS_V1
    const char* text = strategy_get_run_warnings(handle(host));
    require(text != nullptr, "a valid handle returned a NULL warning string");
    result.carrier = true;
    result.text = text;
#else
    // Older headers expose no warning carrier. The real run still executes,
    // and every case below checks its observed element count.
    (void)host;
#endif
    require(host.last_run_status() == status && host.last_error() == failure_text
                && run_failure_code_of(host) == failure_code
                && run_failure_args_of(host) == failure_args,
            "warning reader changed execution status or failure diagnostics");
    auto parsed = pineforge::live::parse_json(result.text);
    require(parsed.kind == Json::Kind::Array, "warnings are not a JSON array");
    require(parsed.dump() == result.text,
            "warning JSON is not compact UTF-8 with sorted object keys");
    for (const auto& element : parsed.items) {
        require(element.kind == Json::Kind::Object && element.members.size() == 2,
                "a warning must contain exactly args and code");
        require(element.at("args").kind == Json::Kind::Object,
                "warning args are not an object");
        const auto code = element.at("code").text();
        require(code.size() >= 3 && code.size() <= 48
                    && code.front() >= 'a' && code.front() <= 'z',
                "warning code has an invalid length or first character");
        for (const char c : code) {
            require((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_',
                    "warning code is not lower snake_case ASCII");
        }
    }
    result.elements = std::move(parsed.items);
    return result;
}

void expect_count(const Warnings& observed, std::size_t count) {
    require(observed.elements.size() == count,
            "warning count: expected " + std::to_string(count) + ", got "
                + std::to_string(observed.elements.size()));
}

void expect_site(const Json& warning, int sec_id, const std::string& requested,
                 const std::string& input) {
    require(warning.at("code").text() == "request_timeframe_not_multiple",
            "wrong warning code");
    const auto& args = warning.at("args");
    require(args.members.size() == 3, "wrong warning argument count");
    require(args.at("sec_id").integer<int>() == sec_id, "wrong warning site");
    require(args.at("requested_tf").text() == requested,
            "wrong requested timeframe literal");
    require(args.at("input_tf").text() == input, "wrong evaluator feed literal");
}

struct Report {
    ReportC value{};
    ~Report() { BacktestEngine::free_report(&value); }
};

// Stands for the evaluator that generated code builds around a request chosen during the
// run. The run's context service knows the request's site while it builds one.
struct Idle final : RuntimeContextEvaluator {
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent&) override {}
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void give_symbol_facts(BacktestEngine& host) {
    host.set_syminfo_session("24x7");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_mintick(0.01);
    host.set_syminfo_pointvalue(1);
    require(host.set_syminfo_string("currency", "USD"), "could not set the currency");
}

class SecurityHost final : public source::PineStrategyHost {
public:
    std::vector<std::pair<int, std::string>> requests;
    std::string symbol;  // of the requests; empty: the chart's own
    std::string chosen;  // the timeframe of a request at site 5 that the run makes on its first bar
    bool lower_tf_array = false;
    bool place_orders = false;
    int calculations = 0;
    std::vector<std::vector<double>> delivered;
    std::vector<double> observed_values;
    std::vector<int> observed_quantities;

    explicit SecurityHost(
            std::vector<std::pair<int, std::string>> sites = {{0, "75"}},
            bool lower = false, bool orders = false)
        : requests(std::move(sites)), lower_tf_array(lower), place_orders(orders) {
        give_symbol_facts(*this);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        delivered.assign(requests.size(), {});
        current_.assign(requests.size(), std::numeric_limits<double>::quiet_NaN());
        observed_values.clear();
        observed_quantities.clear();
        calculations = 0;
        cursor_.reset();
        for (const auto& site : requests) {
            if (lower_tf_array) {
                register_security_lower_tf_eval(site.first, site.second, input_tf_);
            } else if (!symbol.empty()) {
                register_security_eval(site.first, symbol, site.second, input_tf_, false);
            } else {
                register_security_eval(site.first, site.second, input_tf_, false, false);
            }
        }
    }

    void evaluate_security(int sec_id, const Bar& bar, bool publish) override {
        if (!publish) return;
        for (std::size_t i = 0; i < requests.size(); ++i) {
            if (requests[i].first != sec_id) continue;
            delivered[i].push_back(bar.close);
            current_[i] = bar.close;
            return;
        }
        throw std::runtime_error("evaluation named an unregistered security site");
    }

    void on_source_bar(const Bar& chart) override {
        if (!chosen.empty()) {
            if (!cursor_)
                runtime_contexts().get_or_create({5, chosen, {}}, [&] {
                    cursor_.emplace(make_runtime_security_cursor(chosen, false, false, false));
                    return std::make_unique<Idle>();
                });
            const auto index = static_cast<std::uint64_t>(calculations);
            cursor_->feed({chart, index, index + 1}, [](const Bar&, bool) {}, [] {});
        }
        ++calculations;
        if (current_.empty()) return;
        observed_values.push_back(current_.front());
        if (!std::isfinite(current_.front())) return;
        const int quantity = 1 + static_cast<int>(current_.front()) % 5;
        observed_quantities.push_back(quantity);
        if (!place_orders) return;
        // The fixed close request and order body of the selected-timeframe script.
        if (bar_index_ > 6 && bar_index_ % 7 == 3) {
            const double unset = std::numeric_limits<double>::quiet_NaN();
            strategy_entry("L", true, unset, unset, quantity);
        }
        if (bar_index_ > 6 && bar_index_ % 7 == 5) strategy_close("L");
    }

private:
    std::vector<double> current_;
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
};

std::vector<Bar> tape(int count, std::int64_t step = hour_ms) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const double price = 100.0 + i;
        bars.push_back({price, price + 0.5, price - 0.5, price, 1000.0,
                        start_ms + i * step});
    }
    return bars;
}

void run_success(SecurityHost& host, const std::vector<Bar>& bars,
                 const std::string& input = "60", const std::string& chart = "60") {
    host.run(bars.data(), static_cast<int>(bars.size()), input, chart);
    require(host.last_run_status() == 0 && host.last_error().empty(),
            "run failed: " + host.last_error());
    require(host.calculations > 0, "run did not evaluate the chart body");
    Report report;
    host.fill_report(&report.value);
    require(report.value.input_bars_processed == static_cast<std::int64_t>(bars.size()),
            "report did not consume the supplied feed");
}

void single_site() {
    SecurityHost host({{0, "75"}}, false, true);
    run_success(host, tape(24));
    require(host.trade_count() > 0, "the selected-timeframe order body did not trade");
    const auto observed = warnings(host);
    expect_count(observed, 1);
    expect_site(observed.elements[0], 0, "75", "60");
    require(observed.text == single_warning, "single-site canonical warning changed");

    SecurityHost wider({{0, "130"}});
    run_success(wider, tape(24));
    const auto wider_warning = warnings(wider);
    expect_count(wider_warning, 1);
    expect_site(wider_warning.elements[0], 0, "130", "60");
}

void multiple() {
    SecurityHost host({{0, "120"}});
    run_success(host, tape(24));
    require(!host.delivered[0].empty(), "multiple timeframe was not evaluated");
    expect_count(warnings(host), 0);
}

void same_timeframe() {
    SecurityHost host({{0, "60"}});
    run_success(host, tape(24));
    require(host.delivered[0].size() == 24, "same-timeframe delivery changed");
    expect_count(warnings(host), 0);
}

void compatible_calendar() {
    for (const std::string requested : {"D", "W", "M"}) {
        SecurityHost host({{0, requested}});
        run_success(host, tape(24));
        expect_count(warnings(host), 0);
    }
    SecurityHost daily({{0, "W"}});
    run_success(daily, tape(7, 24 * hour_ms), "D", "D");
    expect_count(warnings(daily), 0);
}

// A month doesn't end with a week, and a request for several days counts trading days, of which a week with a day off
// holds fewer. So a chart's own weekly bars can't give either, and the run says so. With daily bars beside them it
// can. The exchange's own days on file give a month its prices, but several days are still counted from the weeks.
void days_over_weeks() {
    const auto weeks = tape(12, 7 * 24 * hour_ms), days = tape(12 * 7, 24 * hour_ms);
    const auto missed = [](SecurityHost& host) {
        auto observed = warnings(host);
        auto& rows = observed.elements;
        rows.erase(std::remove_if(rows.begin(), rows.end(), [](const Json& row) {
            return row.at("code").text() != "request_timeframe_not_multiple";
        }), rows.end());
        return observed;
    };
    for (const std::string requested : {"7D", "14D", "M", "3M"}) {
        SecurityHost host({{0, requested}});
        run_success(host, weeks, "1W", "1W");
        const auto observed = missed(host);
        expect_count(observed, 1);
        expect_site(observed.elements[0], 0, requested, "1W");

        SecurityHost chooser;
        chooser.requests.clear();
        chooser.chosen = requested;
        run_success(chooser, weeks, "1W", "1W");
        const auto chosen = missed(chooser);
        expect_count(chosen, 1);
        expect_site(chosen.elements[0], 5, requested, "1W");

        SecurityHost with_days({{0, requested}});
        require(with_days.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D"),
                "auxiliary feed was refused");
        run_success(with_days, weeks, "1W", "1W");
        expect_count(missed(with_days), 0);

        SecurityHost with_file({{0, requested}});
        require(with_file.set_native_security_feed("D", days.data(), static_cast<int>(days.size())),
                "the exchange's days were refused");
        run_success(with_file, weeks, "1W", "1W");
        expect_count(missed(with_file), requested.back() == 'M' ? 0 : 1);

        SecurityHost chooser_with_file;
        chooser_with_file.requests.clear();
        chooser_with_file.chosen = requested;
        require(chooser_with_file.set_native_security_feed("D", days.data(), static_cast<int>(days.size())),
                "the exchange's days were refused");
        run_success(chooser_with_file, weeks, "1W", "1W");
        expect_count(missed(chooser_with_file), requested.back() == 'M' ? 0 : 1);
    }
    for (const std::string requested : {"W", "2W"}) {
        SecurityHost host({{0, requested}});
        run_success(host, weeks, "1W", "1W");
        expect_count(missed(host), 0);
    }
    for (const std::string requested : {"W", "M", "3M"}) {
        SecurityHost host({{0, requested}});
        run_success(host, days, "1D", "1W");
        expect_count(missed(host), 0);
    }
}

void two_sites() {
    // Register in reverse identity order to exercise canonical element ordering.
    SecurityHost host({{1, "90"}, {0, "75"}});
    run_success(host, tape(24));
    require(!host.delivered[0].empty() && !host.delivered[1].empty(),
            "both requested sites must be evaluated");
    const auto observed = warnings(host);
    expect_count(observed, 2);
    expect_site(observed.elements[0], 0, "75", "60");
    expect_site(observed.elements[1], 1, "90", "60");
    require(observed.text ==
                "[{\"args\":{\"input_tf\":\"60\",\"requested_tf\":\"75\",\"sec_id\":0},"
                "\"code\":\"request_timeframe_not_multiple\"},"
                "{\"args\":{\"input_tf\":\"60\",\"requested_tf\":\"90\",\"sec_id\":1},"
                "\"code\":\"request_timeframe_not_multiple\"}]",
            "two-site canonical warning text changed");
}

// The closes of the 75-minute periods that `count` hours put together. An hour
// counts whole, in the period in which it opens. Four periods fill five hours,
// counted from midnight on, and only the first of the five ends none.
std::vector<double> period_closes(int count) {
    std::vector<double> closes;
    for (int i = 0; i < count; ++i)
        if (i % 24 % 5 != 0) closes.push_back(100.0 + i);
    return closes;
}

void many_bars() {
    SecurityHost host({{0, "75"}}, false, true);
    run_success(host, tape(80));
    // expectation corrected: 80 -> 63, because the hours are put together to the
    // requested periods, as in unchanged_values below.
    require(host.calculations == 80 && host.delivered[0].size() == 63,
            "fixture did not evaluate the same site over all eighty bars");
    const auto observed = warnings(host);
    expect_count(observed, 1);
    expect_site(observed.elements[0], 0, "75", "60");
}

void unchanged_values() {
    SecurityHost host({{0, "75"}}, false, true);
    run_success(host, tape(64));
    // expectation corrected: each of 64 hourly closes -> the closes of 50 periods,
    // because a request is put together from the rows that the run has. TradingView
    // gives periods, never single hours: its recording of 90 minutes on hours is in
    // test_request_no_multiple.cpp.
    require(host.delivered[0] == period_closes(64) && host.delivered[0].size() == 50,
            "the evaluator dropped a period or changed its close");
    require(host.observed_values.size() == 64 && std::isnan(host.observed_values[0])
                && host.observed_quantities.size() == 63,
            "the caller dropped a value or read one before a period had ended");
    // Between two ends the calling bar keeps the last period's close.
    for (int i = 1; i < 64; ++i) {
        const auto index = static_cast<std::size_t>(i);
        const double close = period_closes(i + 1).back();
        require(host.observed_values[index] == close,
                "warning changed a requested close's calling-bar publication");
        require(host.observed_quantities[index - 1] == 1 + static_cast<int>(close) % 5,
                "warning changed the quantity derived from the requested close");
    }
    const auto observed = warnings(host);
    expect_count(observed, observed.carrier ? 1 : 0);
}

void auxiliary_feed() {
    SecurityHost host;
    const auto auxiliary = tape(96, hour_ms / 4);
    require(host.set_aux_security_feed(auxiliary.data(),
                static_cast<int>(auxiliary.size()), "15"),
            "auxiliary feed was refused");
    run_success(host, tape(24));
    require(!host.delivered[0].empty(), "auxiliary evaluator never published");
    expect_count(warnings(host), 0);
}

void silent_kinds() {
    const auto quarters = tape(96, hour_ms / 4);
    SecurityHost array({{0, "15"}}, true);
    require(array.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15"),
            "auxiliary feed was refused");
    run_success(array, tape(24));
    require(array.delivered[0].size() == quarters.size(), "lower-timeframe array was not evaluated");
    expect_count(warnings(array), 0);
}

std::string not_loaded(const std::string& input, const std::string& requested, int site) {
    return "{\"args\":{\"hint\":\"hand in bars of the requested timeframe or finer: as the input of"
           " the run, or beside the chart's bars with strategy_set_aux_security_feed\","
           "\"input_tf\":\"" + input + "\",\"requested_tf\":\"" + requested + "\",\"sec_id\":"
           + std::to_string(site) + ",\"symbol\":\"TEST:A\"},\"code\":\"request_bars_not_loaded\"}";
}

// expectation corrected: silent, or a refusal on a chart fed alone -> one warning
// per request, because a user has to learn how to hand in the missing bars.
void bars_not_loaded() {
    struct Way { const char* input; const char* chart; const char* beside; const char* finest; };
    for (const Way way : {Way{"60", "60", "", "60"}, Way{"60", "120", "", "60"},
                          Way{"60", "60", "30", "30"}}) {
        for (const bool lower : {false, true}) {
            SecurityHost host({{0, "15"}, {1, "5"}}, lower);
            host.set_syminfo_string("tickerid", "TEST:A");
            const auto halves = tape(48, hour_ms / 2);
            if (*way.beside)
                require(host.set_aux_security_feed(halves.data(), 48, way.beside),
                        "auxiliary feed was refused");
            run_success(host, tape(24), way.input, way.chart);
            require(host.delivered[0].empty() && host.delivered[1].empty(),
                    "a request without a loaded bar was evaluated");
            require(warnings(host).text == "[" + not_loaded(way.finest, "15", 0) + ","
                        + not_loaded(way.finest, "5", 1) + "]",
                    "wrong warnings of bars that are not loaded: " + warnings(host).text);
        }
    }
}

// A timeframe chosen in the run warns at its own request, however many chart
// bars read it.
void chosen_bars_not_loaded() {
    struct Chooser final : source::PineStrategyHost {
        int bars = 0;
        void request(std::uint64_t site, const std::string& timeframe, bool lower) {
            runtime_contexts().get_or_create({site, timeframe, {}}, [&] {
                (void)make_runtime_security_cursor(timeframe, false, false, lower);
                return std::make_unique<Idle>();
            });
        }
        void on_source_bar(const Bar&) override {
            request(3, "15", false);
            request(4, "5", true);
            ++bars;
        }
    } host;
    give_symbol_facts(host);
    host.set_syminfo_string("tickerid", "TEST:A");
    const auto bars = tape(24);
    host.run(bars.data(), 24, "60", "60");
    require(host.last_error().empty() && host.bars == 24, "run failed: " + host.last_error());
    require(warnings(host).text
                == "[" + not_loaded("60", "15", 3) + "," + not_loaded("60", "5", 4) + "]",
            "wrong warnings of a chosen timeframe: " + warnings(host).text);
}

void refused_attempt() {
    SecurityHost host;
    const auto bars = tape(24);
    run_success(host, bars);
    const auto first = warnings(host);
    expect_count(first, first.carrier ? 1 : 0);
    auto invalid = bars;
    invalid[1].timestamp = invalid[0].timestamp;
    host.run(invalid.data(), static_cast<int>(invalid.size()), "60", "60");
    require(!host.last_error().empty(), "unordered feed was accepted");
    require(host.calculations == 24, "refused feed entered a new source run");
    Report report;
    host.fill_report(&report.value);
    require(report.value.input_bars_processed == 0 && report.value.trades_len == 0,
            "refused attempt exposed the previous report");
    expect_count(warnings(host), 0);
}

void live_stream() {
    SecurityHost host;
    const auto bars = tape(8);
    require(host.stream_begin(bars.data(), static_cast<int>(bars.size()), "60", "60"),
            "stream begin failed: " + host.last_error());
    const auto first = warnings(host);
    expect_count(first, first.carrier ? 1 : 0);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    require(!host.last_error().empty() && host.stream_is_realtime(),
            "batch call was not refused over the live stream");
    const auto retained = warnings(host);
    expect_count(retained, retained.carrier ? 1 : 0);
    if (retained.carrier) expect_site(retained.elements[0], 0, "75", "60");
    // Cleanup only: whether a stream can still end after a refused call is not
    // what this row pins (the engine answers false there with or without the
    // warnings), so the result is not asserted.
    host.stream_end();
}

// The night before the day, a comma and no named days.
constexpr const char* unnamed_days = "1900-0745,0830-1320";
constexpr const char* unnamed_days_warning =
    "[{\"args\":{\"session\":\"1900-0745,0830-1320\"},"
    "\"code\":\"session_days_not_named\"}]";

// Two hours of five-minute bars on a Monday, from the given hour on.
std::vector<Bar> monday(int hour) {
    auto bars = tape(24, hour_ms / 12);
    for (auto& bar : bars) bar.timestamp += hour * hour_ms;
    return bars;
}

void session_days() {
    const struct {
        const char* hours;
        int opens;
        const char* expected;
    } rows[] = {
        {unnamed_days, 19, unnamed_days_warning},
        {"1900-0745U0830-1320", 19, "[]"},
        {"1900-0745,0830-1320:23456", 19, "[]"},
        {"0900-1130,1230-1600", 9, "[]"},
        {"1700-1600", 19, "[]"},
        // The evening before the day can end before midnight.
        {"2100-2300,0900-1130", 21,
         "[{\"args\":{\"session\":\"2100-2300,0900-1130\"},\"code\":\"session_days_not_named\"}]"},
        // The night after the day is open on Friday and never on Sunday.
        {"0845-1345,1500-0500", 15, "[]"},
    };
    std::string wrong;
    for (const auto& row : rows) {
        SecurityHost host;
        host.requests.clear();
        host.set_syminfo_session(row.hours);
        run_success(host, monday(row.opens), "5", "5");
        const auto observed = warnings(host);
        if (observed.text != row.expected)
            wrong += std::string("\n  ") + row.hours + " gave " + observed.text;
    }
    require(wrong.empty(), "warnings do not follow the hours:" + wrong);
}

void session_days_of_another_symbol() {
    // Two requests share the warning, even when the symbol has no bars to deliver.
    // If the chart already warned, its hours stay in the message.
    const struct {
        const char* chart;
        const char* requested;
        const char* expected;
    } rows[] = {
        {"24x7", unnamed_days, unnamed_days_warning},
        {"24x7", "1900-0745,0830-1320:23456", "[]"},
        {"24x7", "1900-0745U0830-1320", "[]"},
        {unnamed_days, "1800-0700,0830-1320", unnamed_days_warning},
    };
    for (const auto& row : rows) {
        // A host that has run keeps its chart hours, so each row has its own.
        SecurityHost host({{1, "5"}, {2, "5"}});
        host.symbol = "TEST:B";
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session(row.chart);
        require(host.set_syminfo_string("tickerid", "TEST:A")
                    && host.set_symbol_facts(host.symbol, "timezone", "UTC")
                    && host.set_symbol_facts(host.symbol, "session", row.requested)
                    && host.set_symbol_feed(host.symbol, "5", nullptr, nullptr, 0),
                "could not set up the requested symbol");
        run_success(host, monday(19), "5", "5");
        const auto observed = warnings(host).text;
        require(observed == row.expected, std::string("chart ") + row.chart + ", requested "
                    + row.requested + ": expected " + row.expected + ", got " + observed);
    }
}

void session_days_each_run() {
    SecurityHost host;
    host.requests.clear();
    host.set_syminfo_session(unnamed_days);
    for (const char* run : {"first", "second"}) {
        run_success(host, monday(19), "5", "5");
        const auto observed = warnings(host);
        require(observed.text == unnamed_days_warning,
                std::string(run) + " run gave " + observed.text);
    }
}

void session_days_live() {
    SecurityHost host;
    host.requests.clear();
    host.set_syminfo_session(unnamed_days);
    auto bars = monday(19);
    const Bar next = bars.back();
    bars.pop_back();
    require(host.stream_begin(bars.data(), static_cast<int>(bars.size()), "5", "5"),
            "stream begin failed: " + host.last_error());
    const auto first = warnings(host);
    require(first.text == unnamed_days_warning, "the stream's start gave " + first.text);
    require(host.stream_push_bar(next) && host.stream_is_realtime(),
            "live bar was refused: " + host.last_error());
    const auto retained = warnings(host);
    require(retained.text == unnamed_days_warning, "a live bar later gave " + retained.text);
    require(host.stream_end(), "stream did not end");
}

// expectation corrected: args had only the session; now the run also says what to do, in `hint`
// (docs/pages/report-schema.md).
std::string outside_hours_warning(const std::string& hours) {
    return R"([{"args":{"hint":"some of the chart's bars open outside these hours. If every day has a bar at the )"
           R"(close and none at the opening, the file stamps each bar at its end: stamp it at its opening. For )"
           R"(early and late bars give session the hours that they cover and set session_kind to extended",)"
           R"("session":")" + hours + R"("},"code":"bars_outside_named_hours"}])";
}
const std::string outside_warning = outside_hours_warning("0930-1600");

// What a run says of the first date with bars that its hours don't name.
std::string unnamed_day_warning(const std::string& first_day, const std::string& hours, const std::string& hint) {
    return "[{\"args\":{\"first_day\":\"" + first_day + "\",\"hint\":\"" + hint + "\",\"session\":\"" + hours
        + "\"},\"code\":\"bars_on_unnamed_day\"}]";
}

// On this Monday in January, local midnight is 05:00 UTC.
std::vector<Bar> five_minute_bars(int first, int last) {
    auto bars = tape((last - first) / 5 + 1, hour_ms / 12);
    for (auto& bar : bars) bar.timestamp += 5 * hour_ms + first * (hour_ms / 60);
    return bars;
}

void chart_hours(const char* session, const std::vector<Bar>& bars, const std::string& expected,
                 const char* timeframe = "5") {
    SecurityHost host;
    host.requests.clear();
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session(session);
    run_success(host, bars, timeframe, timeframe);
    const auto observed = warnings(host);
    require(observed.text == expected, "expected " + std::string(expected) + ", got " + observed.text);
}

void outside_hours_each_run() {
    SecurityHost host;
    host.requests.clear();
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("0930-1600");
    // These hours describe the early and late bars but do not set the day's opening.
    require(host.set_syminfo_string("extended_hours", "0400-2000"), "could not set extended hours");
    const auto bars = five_minute_bars(8 * 60, 17 * 60);
    for (const char* run : {"first", "second"}) {
        run_success(host, bars, "5", "5");
        const auto observed = warnings(host);
        require(observed.text == outside_warning, std::string(run) + " run gave " + observed.text);
    }
}

void outside_hours_live() {
    SecurityHost host;
    host.requests.clear();
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("0930-1600");
    const auto bars = five_minute_bars(15 * 60 + 45, 16 * 60 + 5);
    require(host.stream_begin(bars.data(), 3, "5", "5"), "stream begin failed: " + host.last_error());
    expect_count(warnings(host), 0);
    // 15:55 opens inside the session. The first bar outside it opens at 16:00.
    for (std::size_t i = 3; i < bars.size(); ++i) {
        require(host.stream_push_bar(bars[i]) && host.stream_is_realtime(),
                "live bar was refused: " + host.last_error());
        const auto observed = warnings(host);
        require(observed.text == outside_warning, "live bar gave " + observed.text);
    }
    require(host.stream_end(), "stream did not end");
}

// A chart of days that the run joins from shorter bars leaves out those outside the hours, and the run
// says how many and how to count them.
std::string left_out_warning(int bars, const std::string& hours) {
    return R"([{"args":{"bars":)" + std::to_string(bars)
        + R"(,"hint":"a chart of days, weeks or months takes only the bars that open inside the hours; to count the )"
          R"(others, too, give session the hours that they cover and set session_kind to extended","session":")"
        + hours + R"("},"code":"bars_outside_named_hours"}])";
}
// With the word "extended" it takes them all.
void outside_hours_left_out() {
    const auto bars = five_minute_bars(8 * 60, 17 * 60);  // 18 before the open, 13 from the close on
    const auto left_out = left_out_warning(31, "0930-1600");
    for (const bool live : {false, true}) {
        for (const char* kind : {"regular", "extended"}) {
            SecurityHost host;
            host.requests.clear();
            host.set_syminfo_timezone("America/New_York");
            host.set_syminfo_session("0930-1600");
            require(host.set_syminfo_string("session_kind", kind), "could not set the kind of the session");
            const int count = static_cast<int>(bars.size());
            if (live) (void)host.stream_begin(bars.data(), count, "5", "D");
            else host.run(bars.data(), count, "5", "D");
            require(host.last_run_status() == 0 && host.last_error().empty(), "run failed: " + host.last_error());
            const auto observed = warnings(host);
            const std::string expected = kind == std::string("regular") ? left_out : "[]";
            require(observed.text == expected, std::string(live ? "live, " : "over history, ") + kind + ": expected "
                        + expected + ", got " + observed.text);
        }
    }
}

// Bars of days or weeks can be stamped at the close of their own session. The run says so once, and what
// to do. Bars that count for the session which opens next, or whose stamp is only a date, are right.
void days_stamped_at_a_close() {
    struct Row {
        const char* name;
        const char* hours;
        int clock, first, last;  // the time in New York as hhmm, and the weekdays from Sunday, 0
        const char* timeframe;
        const char* called;      // what the warning calls the bars; null: no warning
    };
    const Row rows[] = {
        {"a share's days at 16:00", "0930-1600", 1600, 1, 5, "D", "daily"},
        {"a share's weeks at 16:00", "0930-1600", 1600, 5, 5, "W", "weekly"},
        {"a share's days at 09:30", "0930-1600", 930, 1, 5, "D", nullptr},
        {"gold's days at 17:00", "1800-1700", 1700, 0, 4, "D", nullptr},
        {"gold's days at 17:00, with their days named", "1800-1700:23456", 1700, 0, 4, "D", nullptr},
        {"gold's weeks from Friday, 17:00", "1800-1700", 1700, 5, 5, "W", nullptr},
        {"gold's days at 18:00", "1800-1700", 1800, 0, 4, "D", nullptr},
        // Nothing opens on Friday's evening, so these are stamped where they end.
        {"days at 17:00, one on Friday", "1800-1700", 1700, 1, 5, "D", "daily"},
        {"days at 17:00, one on Friday, with their days named", "1800-1700:23456", 1700, 1, 5, "D", "daily"},
        {"days at 17:00 beside hours without a break", "1700-1700", 1700, 0, 4, "D", nullptr},
        {"dates at midnight, where the hours end", "0930-0000", 0, 1, 6, "D", nullptr},
        {"dates at midnight UTC, where the hours end", "0930-1900", 1900, 0, 5, "D", nullptr},
        {"days of a market that never closes", "0000-0000", 0, 0, 6, "D", nullptr},
    };
    for (const auto& row : rows) {
        const int per_week = row.last - row.first + 1;
        auto bars = tape(3 * per_week);
        for (int i = 0; i < 3 * per_week; ++i) {
            // Sunday, 7 January 2024, comes six days after the tape's first bar. New York is five
            // hours behind UTC.
            const int day = 6 + i / per_week * 7 + row.first + i % per_week;
            bars[static_cast<std::size_t>(i)].timestamp =
                start_ms + (24 * day + row.clock / 100 + 5) * hour_ms + row.clock % 100 * (hour_ms / 60);
        }
        const std::string expected = row.called
            ? std::string(R"([{"args":{"hint":"The run's )") + row.called
                + R"( bars are stamped at the session's close. Stamp them at its opening; else a requested week )"
                  R"(or month can begin with its last day, come a bar late, or in a live run end without its last )"
                  R"(day.","session":")" + row.hours + R"("},"code":"days_stamped_at_a_close"}])"
            : "[]";
        for (const bool live : {false, true}) {
            SecurityHost host;
            host.requests.clear();
            host.set_syminfo_timezone("America/New_York");
            host.set_syminfo_session(row.hours);
            const int count = static_cast<int>(bars.size());
            if (live) (void)host.stream_begin(bars.data(), count, row.timeframe, row.timeframe);
            else host.run(bars.data(), count, row.timeframe, row.timeframe);
            require(host.last_run_status() == 0 && host.last_error().empty(),
                    std::string(row.name) + ": the run failed: " + host.last_error());
            const auto observed = warnings(host);
            require(observed.text == expected, std::string(row.name) + (live ? ", live" : ", over history")
                        + ": expected " + expected + ", got " + observed.text);
        }
    }
}

constexpr const char* percent_warning =
    R"([{"args":{"default_qty_type":"percent_of_equity"},"code":"quantity_step_missing"}])";
constexpr const char* cash_warning =
    R"([{"args":{"default_qty_type":"cash"},"code":"quantity_step_missing"}])";

class SizingHost final : public source::PineStrategyHost {
public:
    explicit SizingHost(QtyType kind) {
        give_symbol_facts(*this);
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(kind);
        config.default_qty_value = kind == QtyType::CASH ? 1000 : 10;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ % 4 == 0) strategy_entry("L", true);
        if (bar_index_ % 4 == 2) strategy_close("L");
    }
};

void quantity_step(QtyType kind, double step, const char* expected) {
    SizingHost host(kind);
    if (step > 0) host.set_syminfo_metadata("qty_step", step);
    const auto bars = tape(24);
    // Several trades share one declaration.
    host.run(bars.data(), static_cast<int>(bars.size()));
    require(host.last_run_status() == 0 && host.trade_count() > 1,
            "expected several trades: " + host.last_error());
    const auto observed = warnings(host);
    require(observed.text == expected, "expected " + std::string(expected) + ", got " + observed.text);
}

void quantity_override(QtyType declared, QtyType effective, const char* expected) {
    SizingHost host(declared);
    source::StrategyOverrides settings;
    settings.default_qty_type = static_cast<int>(effective);
    settings.default_qty_value = 5;
    const auto bars = tape(24);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60", {}, SymInfo{}, &settings);
    require(host.last_run_status() == 0 && host.last_error().empty(),
            "run with overrides failed: " + host.last_error());
    const auto observed = warnings(host);
    require(observed.text == expected, "expected " + std::string(expected) + ", got " + observed.text);
}

void quantity_step_live() {
    SizingHost host(QtyType::CASH);
    const auto bars = tape(9);
    require(host.stream_begin(bars.data(), 8, "60", "60"),
            "stream begin failed: " + host.last_error());
    const auto first = warnings(host);
    require(first.text == cash_warning, "stream start gave " + first.text);
    require(host.stream_push_bar(bars.back()) && host.stream_is_realtime(),
            "live bar was refused: " + host.last_error());
    const auto next = warnings(host);
    require(next.text == cash_warning, "a live bar later gave " + next.text);
    require(host.stream_end(), "stream did not end");
}

void native_without_quantity_step() {
    struct Host final : NativeStrategyHost {
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } host;
    NativeRunSpec spec;
    spec.identity = {"native sizing", 1};
    spec.input_tf = spec.script_tf = "60";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.tickerid = "sample";
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    require(host.configure_native(spec).status == NativeSetupStatus::Applied, "native setup refused");
    const auto bars = tape(2);
    host.run(bars.data(), static_cast<int>(bars.size()));
    require(host.native_state().kind == NativeLifecycleKind::Completed, host.last_error());
    expect_count(warnings(host), 0);
}

// Hourly bars from Monday, 1 January 2024 on: so many a day, each day from `first` o'clock.
std::vector<Bar> hours_of(const std::vector<int>& counts, int first) {
    std::vector<Bar> bars;
    for (std::size_t day = 0; day < counts.size(); ++day)
        for (int i = 0; i < counts[day]; ++i) {
            const double price = 100.0 + static_cast<double>(bars.size());
            const auto hour = static_cast<std::int64_t>(day) * 24 + first + i;
            bars.push_back({price, price, price, price, 1.0, start_ms + hour * hour_ms});
        }
    return bars;
}

// The usual day has six of them. Wednesday the 3rd stops after three, Friday the 5th after
// two, and Monday the 8th comes behind the weekend.
constexpr const char* six_hours = "0900-1500:23456";
const std::vector<int> two_short_days{6, 6, 3, 6, 2, 0, 0, 6};

struct Late {
    int days;
    const char* first;
    const char* requested;
    int site;
};

std::string text_of(const std::vector<Late>& rows) {
    std::string text = "[";
    for (const auto& row : rows)
        text += (text.size() > 1 ? "," : "") + ("{\"args\":{\"days\":" + std::to_string(row.days))
            + ",\"first_day\":\"" + row.first + "\",\"requested_tf\":\"" + row.requested
            + "\",\"sec_id\":" + std::to_string(row.site) + "},\"code\":\"request_ended_next_day\"}";
    return text + "]";
}

void set_hours(SecurityHost& host, const char* type, const char* hours) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    host.set_syminfo_type(type);
}

using Corrections = std::vector<std::pair<int, const char*>>;
const Corrections both_days{{20240103, "0900-1200"}, {20240105, "0900-1100"}};
const Corrections one_day{{20240103, "0900-1200"}};
const Corrections another_day{{20240109, "0900-1200"}};

// The chart's bars stop before a requested bar has ended, so that its value comes with the
// first bar of the next day. That is counted for each request. A list that names the day
// brings the value on the day itself, and so does the kind of a symbol without a list.
void late_ends() {
    const std::vector<Late> each{{2, "2024-01-03", "D", 0}, {2, "2024-01-03", "240", 1},
                                 {1, "2024-01-05", "W", 2}, {2, "2024-01-03", "1440", 3}};
    const std::vector<Late> friday{{1, "2024-01-05", "D", 0}, {1, "2024-01-05", "240", 1},
                                   {1, "2024-01-05", "W", 2}, {1, "2024-01-05", "1440", 3}};
    const struct {
        const char* name;
        const char* type;
        const char* hours;
        int first;
        std::vector<int> counts;
        Corrections listed;
        std::vector<Late> expected;
    } rows[] = {
        {"no list", "cfd", six_hours, 9, two_short_days, {}, each},
        {"both days listed", "cfd", six_hours, 9, two_short_days, both_days, {}},
        {"Wednesday listed", "cfd", six_hours, 9, two_short_days, one_day, friday},
        {"no list, days that end with their last bar", "stock", six_hours, 9, two_short_days, {}, {}},
        {"another day listed", "stock", six_hours, 9, two_short_days, another_day, each},
        {"round the clock", "crypto", "24x7", 9, two_short_days, {}, {}},
        // Wednesday has three bars, all of them on Tuesday evening.
        {"nights", "forex", "1800-1700:23456", -6, {23, 23, 3, 23, 23}, {},
         {{1, "2024-01-03", "D", 0}, {1, "2024-01-03", "240", 1}, {1, "2024-01-03", "1440", 3}}},
    };
    std::string wrong;
    for (const auto& row : rows)
        // Beside a request of 1440 minutes the source host steps them all, else the kernel does.
        for (const bool with_1440 : {true, false}) {
            SecurityHost host({{0, "D"}, {1, "240"}, {2, "W"}, {3, "1440"}});
            auto expected = row.expected;
            if (!with_1440) {
                host.requests.pop_back();
                if (!expected.empty()) expected.pop_back();
            }
            set_hours(host, row.type, row.hours);
            for (const auto& day : row.listed)
                require(host.add_session_correction(day.first, day.second), "a short day was refused");
            run_success(host, hours_of(row.counts, row.first));
            const auto observed = warnings(host).text;
            if (observed != text_of(expected))
                wrong += std::string("\n  ") + row.name + (with_1440 ? ", with 1440" : "")
                    + ": expected " + text_of(expected) + ", got " + observed;
        }
    require(wrong.empty(), "the late values are not counted right:" + wrong);
}

// Another symbol's day closes at the usual close, whatever the kind of the chart's symbol.
void late_ends_of_another_symbol() {
    std::vector<Bar> days;
    std::vector<std::int64_t> closes;
    std::vector<std::pair<std::int64_t, std::int64_t>> all;  // the trading days of the chart's symbol
    for (std::size_t day = 0; day < two_short_days.size(); ++day) {
        if (!two_short_days[day]) continue;
        const auto midnight = start_ms + static_cast<std::int64_t>(day) * 24 * hour_ms;
        days.push_back({1, 1, 1, 1, 1, midnight + 9 * hour_ms});
        closes.push_back(midnight + 15 * hour_ms);
        all.emplace_back(midnight + 9 * hour_ms, midnight + (9 + two_short_days[day]) * hour_ms);
    }
    // The short days can be listed by their dates or in the list of all trading days.
    for (const char* type : {"cfd", "stock"})
        for (const char* listed : {"no list", "listed", "listed with all trading days"}) {
            SecurityHost host({{0, "1D"}});
            host.symbol = "TEST:B";
            set_hours(host, type, six_hours);
            require(host.set_syminfo_string("tickerid", "TEST:A")
                        && host.set_symbol_facts(host.symbol, "timezone", "UTC")
                        && host.set_symbol_facts(host.symbol, "session", six_hours)
                        && host.set_symbol_feed(host.symbol, "1D", days.data(), closes.data(),
                                                static_cast<int>(days.size())),
                    "the other symbol was refused: " + host.last_error());
            const std::string how = listed;
            if (how == "listed")
                for (const auto& day : both_days)
                    require(host.add_session_correction(day.first, day.second), "a short day was refused");
            else if (how != "no list")
                require(host.set_symbol_calendar(all), "the list was refused");
            run_success(host, hours_of(two_short_days, 9));
            const auto observed = warnings(host).text;
            const auto expected = how != "no list" ? std::string("[]") : text_of({{2, "2024-01-03", "1D", 0}});
            require(observed == expected, std::string(type) + ", " + how + ": expected " + expected + ", got "
                        + observed);
        }
}

// A run that is live from the second day on says what the run over all bars says, with
// finished bars and with trades. A reader can ask in between.
void late_ends_live() {
    const auto bars = hours_of(two_short_days, 9);
    const auto expected = text_of({{2, "2024-01-03", "D", 0}, {2, "2024-01-03", "240", 1},
                                   {1, "2024-01-05", "W", 2}});
    const auto halfway = text_of({{1, "2024-01-03", "D", 0}, {1, "2024-01-03", "240", 1}});
    for (const bool trades : {false, true}) {
        SecurityHost host({{0, "D"}, {1, "240"}, {2, "W"}});
        set_hours(host, "cfd", six_hours);
        require(host.stream_begin(bars.data(), 6, "60", "60"), "stream begin failed: " + host.last_error());
        const std::string how = trades ? "trades: " : "finished bars: ";
        for (std::size_t i = 6; i < bars.size(); ++i) {
            const auto open = bars[i].timestamp;
            // A finished bar behind a day that stopped early needs the word that nothing traded.
            const bool taken = trades
                ? host.stream_push_tick({open, i, bars[i].close, 1}) && host.stream_advance_time(open + hour_ms)
                : host.stream_advance_time(open) && host.stream_push_bar(bars[i]);
            require(taken, how + "bar " + std::to_string(i) + " was refused: " + host.last_error());
            if (i != 16) continue;  // the second bar of Thursday
            const auto observed = warnings(host).text;
            require(observed == halfway, how + "expected " + halfway + ", got " + observed);
        }
        const auto observed = warnings(host).text;
        require(observed == expected, how + "expected " + expected + ", got " + observed);
        require(host.stream_end(), how + "the stream did not end: " + host.last_error());
    }
}

// A timeframe chosen during the run is counted like one known before it.
void late_ends_chosen() {
    SecurityHost host;
    host.requests.clear();
    host.chosen = "D";
    set_hours(host, "cfd", six_hours);
    run_success(host, hours_of(two_short_days, 9));
    const auto expected = text_of({{2, "2024-01-03", "D", 5}});
    const auto observed = warnings(host).text;
    require(observed == expected, "expected " + expected + ", got " + observed);
}

// From Monday, 1 January 2024, to Monday the 15th, which stops after three hours. No bar
// comes on Wednesday the 3rd, on Tuesday the 9th and at the weekends.
const std::vector<int> two_empty_days{6, 6, 0, 6, 6, 0, 0, 6, 0, 6, 6, 6, 0, 0, 3};

std::string counted_text(int days, const char* first) {
    return "[{\"args\":{\"days\":" + std::to_string(days) + ",\"first_day\":\"" + first
        + "\",\"hint\":\"if the market was closed on it, name it in session_holidays\","
          "\"requested_tf\":\"8D\"},\"code\":\"weekday_without_bars_counted\"}]";
}

// Where the hours end a day, because of a list or the kind of the symbol, a request for
// several days counts a weekday without a bar, too. The run says so once, whether the
// timeframe is known before it or chosen during it.
void counted_weekdays() {
    const struct {
        const char* name;
        const char* type;
        const char* hours;
        std::vector<int> holidays;
        bool short_day;  // the last day is listed with its hours
        std::string expected;
    } rows[] = {
        {"no list", "cfd", six_hours, {}, false, counted_text(2, "2024-01-03")},
        {"one of them listed as off", "cfd", six_hours, {20240109}, false, counted_text(1, "2024-01-03")},
        {"both listed as off", "cfd", six_hours, {20240103, 20240109}, false, "[]"},
        {"round the clock", "crypto", "24x7", {}, false, counted_text(2, "2024-01-03")},
        {"no list, only days with bars count", "stock", six_hours, {}, false, "[]"},
        {"another day listed", "stock", six_hours, {}, true, counted_text(2, "2024-01-03")},
    };
    std::string wrong;
    for (const auto& row : rows)
        for (const bool chosen : {false, true}) {
            SecurityHost host({{0, "8D"}, {1, "2D"}});
            if (chosen) {
                host.requests.clear();
                host.chosen = "8D";
            }
            set_hours(host, row.type, row.hours);
            for (const int day : row.holidays)
                require(host.add_session_holiday(day), "a day off was refused");
            if (row.short_day)
                require(host.add_session_correction(20240115, "0900-1200"), "a short day was refused");
            run_success(host, hours_of(two_empty_days, 9));
            const auto observed = warnings(host).text;
            if (observed != row.expected)
                wrong += std::string("\n  ") + row.name + (chosen ? ", chosen during the run" : "")
                    + ": expected " + row.expected + ", got " + observed;
        }
    require(wrong.empty(), "the weekdays without a bar are not told right:" + wrong);
}

// From Monday, 1 January 2024, to Monday the 8th, with bars on the Saturday, too. The hours
// name their days, but not that one. A script that requests a day or several hears once what
// became of the date, whether the timeframe is known before the run or chosen during it. A week
// and a month hold its bars anyway, and a chart without a request says nothing.
void a_date_beside_named_days() {
    const std::vector<int> days{6, 6, 6, 6, 6, 6, 0, 6}, nights{23, 23, 23, 23, 23, 20, 0, 23};
    const std::vector<int> sunday_evenings{23, 23, 23, 23, 23, 0, 0, 23};
    constexpr const char *over_midnight = "1800-1700:23456", *night_and_day = "1800-0500,0900-1500:23456";
    // From Monday to Friday a day part and the night behind it.
    auto nights_and_days = hours_of({6, 6, 6, 6, 6, 0, 0, 6}, 9);
    for (const Bar& bar : hours_of({11, 11, 11, 11, 11}, 18)) nights_and_days.push_back(bar);
    std::sort(nights_and_days.begin(), nights_and_days.end(),
              [](const Bar& a, const Bar& b) { return a.timestamp < b.timestamp; });
    constexpr const char* as_a_day =
        "the hours don't name this date, but it has bars, so it was taken as a trading day;"
        " list it with its hours in session_corrections to say so for good";
    const auto taken = unnamed_day_warning("2024-01-06", six_hours, as_a_day);
    // expectation corrected: "these bars are in no day", also without a request and for a week or a month ->
    // the text of every other date, and only for a day, because "hours that run over midnight follow the same
    // rule" (docs/pages/mtf.md).
    const auto taken_at_night = unnamed_day_warning("2024-01-06", over_midnight, as_a_day);
    constexpr const char* night_apart = "1800-0800,0900-1700:23456";
    const auto goes_on = unnamed_day_warning(
        "2024-01-06", night_apart, "the hours don't name this date, so its bars count for the next trading day; if the"
                                   " market traded on it, list it with its hours in session_corrections");
    constexpr const char* in_no_day =
        "neither the hours nor the list of all trading days name this date, so its bars are in no day;"
        " if the market traded on it, put it on the list";
    const struct {
        const char* name;
        const char* hours;
        const char* requested;  // if anything
        bool chosen;
        const char* chart;
        Corrections listed;
        std::string expected;
        bool until_noon = false;  // The list of all trading days has the Saturday, up to 12:00.
        bool friday_night = true;  // Hours over midnight trade then. Otherwise their week opens on Sunday evening.
        bool left_out = false;  // That list has every other date and leaves the Saturday out.
    } rows[] = {
        {"no request", six_hours, "", false, "60", {}, "[]"},
        {"no request, hours over midnight", over_midnight, "", false, "60", {}, "[]"},
        {"no request, hours over midnight, and the date is listed", over_midnight, "", false, "60",
         {{20240106, "1800-1400"}}, "[]"},
        {"no request, hours over midnight that name no days", "1800-1700", "", false, "60", {}, "[]"},
        {"no request, hours over midnight, no bars on the date", over_midnight, "", false, "60", {}, "[]", false, false},
        {"no request, hours over midnight, a daily chart", over_midnight, "", false, "D", {}, "[]"},
        {"no request, hours over midnight listed by weekday", "1800-1700:3456|1800-1700:2", "", false, "60", {}, "[]"},
        // Friday's night belongs to Monday there.
        {"no request, a night apart from the day", night_and_day, "", false, "60", {}, "[]"},
        {"a day", six_hours, "D", false, "60", {}, taken},
        {"two days, chosen during the run", six_hours, "2D", true, "60", {}, taken},
        {"two days on a daily chart", six_hours, "2D", false, "D", {}, taken},
        {"a week", six_hours, "W", false, "60", {}, "[]"},
        {"a day, and the date is listed", six_hours, "D", false, "60", {{20240106, "0900-1500"}}, "[]"},
        {"a day, and the date is listed with fewer hours than bars", six_hours, "D", false, "60", {}, "[]", true},
        {"a day, and the list of all trading days leaves the date out", six_hours, "D", false, "60", {},
         unnamed_day_warning("2024-01-06", six_hours, in_no_day), false, true, true},
        {"a day, and the hours name no days", "0900-1500", "D", false, "60", {}, "[]"},
        {"a day, hours over midnight", over_midnight, "D", false, "60", {}, taken_at_night},
        {"a day, hours over midnight, and the list of all trading days leaves the date out", over_midnight, "D", false,
         "60", {}, unnamed_day_warning("2024-01-06", over_midnight, in_no_day), false, true, true},
        {"a week, hours over midnight", over_midnight, "W", false, "60", {}, "[]"},
        {"a month, hours over midnight, chosen during the run", over_midnight, "M", true, "60", {}, "[]"},
        {"a day, a night apart from the day", night_apart, "D", false, "60", {}, goes_on},
        {"a week, a night apart from the day", night_apart, "W", false, "60", {}, "[]"},
        {"a day, a night apart from the day, and the date is listed", night_apart, "D", false, "60",
         {{20240106, "1800-0800,0900-1400"}}, "[]"},
        // expectation corrected: [] -> the value of that day came with Monday's first bar, because its bars stop
        // three hours before the listed ones do. "A date with hours of its own is a trading date with exactly
        // these hours" (docs/pages/timeframes.md), also a Saturday beside hours with a night.
        {"a day, a night apart from the day, and the date is listed with more hours than bars", night_apart, "D",
         false, "60", {{20240106, "1800-0800,0900-1700"}}, text_of({{1, "2024-01-06", "D", 0}})},
    };
    std::string wrong;
    for (const auto& row : rows) {
        SecurityHost host({{0, row.requested}});
        if (row.chosen || !*row.requested) host.requests.clear();
        if (row.chosen) host.chosen = row.requested;
        set_hours(host, "stock", row.hours);
        for (const auto& day : row.listed)
            require(host.add_session_correction(day.first, day.second), "the date was refused");
        const std::string hours = row.hours;
        const bool night = hours.rfind("1800-", 0) == 0;
        std::vector<std::pair<std::int64_t, std::int64_t>> all;
        for (std::size_t day = 0; (row.until_noon || row.left_out) && day < days.size(); ++day) {
            const auto open = start_ms + (static_cast<std::int64_t>(day) * 24 + (night ? -6 : 9)) * hour_ms;
            const int length = day == 5 ? (row.until_noon ? 3 : 0) : night ? 23 : 6;
            if (days[day] && length) all.emplace_back(open, open + length * hour_ms);
        }
        require(all.empty() || host.set_symbol_calendar(all), "the list was refused");
        auto hourly = hours == night_and_day ? nights_and_days
            : night ? hours_of(row.friday_night ? nights : sunday_evenings, -6) : hours_of(days, 9);
        if (hours == night_apart) {
            // Five days with the nights behind them, the Saturday's day part and the next Monday's.
            hourly = hours_of({8, 8, 8, 8, 8, 5, 0, 8}, 9);
            for (const Bar& bar : hours_of({14, 14, 14, 14, 14}, 18)) hourly.push_back(bar);
            std::sort(hourly.begin(), hourly.end(),
                      [](const Bar& a, const Bar& b) { return a.timestamp < b.timestamp; });
        }
        run_success(host, hourly, "60", row.chart);
        const auto observed = warnings(host).text;
        if (observed != row.expected)
            wrong += std::string("\n  ") + row.name + ": expected " + row.expected + ", got " + observed;
    }
    // A live run hears it from the bars with which it begins: it takes no such date later.
    SecurityHost live({{0, "D"}});
    set_hours(live, "stock", six_hours);
    const auto bars = hours_of(days, 9);
    require(live.stream_begin(bars.data(), 36, "60", "60"), "stream begin failed: " + live.last_error());
    const auto observed = warnings(live).text;
    if (observed != taken) wrong += "\n  live: expected " + taken + ", got " + observed;
    require(live.stream_end(), "the stream did not end: " + live.last_error());
    require(wrong.empty(), "a date beside the named days is not told right:" + wrong);
}

// Two weeks from Monday, 1 January 2024, with trading from 9:00 to 15:00. Wednesday the 3rd and
// Thursday the 4th open at another time, and Monday the 8th is off, as the list of all trading days
// says. A chart that the run joins from hours counts its bars from 9:00 all the same
// (docs/pages/timeframes.md). The run names the first such day, unless it has hours of its own, too.
void days_that_only_the_list_opens_late() {
    const struct {
        const char* name;
        const char* chart;
        int opens;              // on both days
        int own_hours;          // how many of the two have them
        bool listed;            // whether the run has that list
        const char* first_day;  // that it names, if any
    } rows[] = {
        {"the list alone", "120", 10, 0, true, "2024-01-03"},
        {"the list alone, an early opening", "120", 8, 0, true, "2024-01-03"},
        {"the list alone, a daily chart", "D", 10, 0, true, "2024-01-03"},
        {"the list, and hours of the first day", "120", 10, 1, true, "2024-01-04"},
        {"the list, and hours of both days", "120", 10, 2, true, ""},
        {"hours of both days alone", "120", 10, 2, false, ""},
        {"an opening with a chart bar", "120", 11, 0, true, ""},
        {"the chart's own bars", "60", 10, 0, true, ""},
        {"the usual opening", "120", 9, 0, true, ""},
        // The first week opens on Monday and the second one on Tuesday, both at the usual time.
        {"a weekly chart", "W", 10, 0, true, ""},
    };
    std::string wrong;
    for (const auto& row : rows)
        for (const bool live : {false, true}) {
            // Without hours of the date's own a live run refuses a bar ahead of the usual opening.
            if (live && row.opens < 9) continue;
            SecurityHost host;
            host.requests.clear();
            set_hours(host, "stock", "0900-1500");
            std::vector<Bar> bars;
            std::vector<std::pair<std::int64_t, std::int64_t>> list;
            for (const int day : {0, 1, 2, 3, 4, 8, 9, 10, 11}) {
                const auto midnight = start_ms + day * 24 * hour_ms;
                const int opens = day == 2 || day == 3 ? row.opens : 9;
                for (int hour = opens; hour < 15; ++hour)
                    bars.push_back({100, 100, 100, 100, 1, midnight + hour * hour_ms});
                list.emplace_back(midnight + opens * hour_ms, midnight + 15 * hour_ms);
            }
            bool taken = !row.listed || host.set_symbol_calendar(list);
            for (int day = 0; day < row.own_hours; ++day)
                taken = taken && host.add_session_correction(20240103 + day, "1000-1500");
            require(taken, "the trading days were refused");
            if (live) {
                taken = host.stream_begin(bars.data(), 12, "60", row.chart);  // the first two days
                // The list alone doesn't tell that no bar is missing ahead of a row.
                for (std::size_t i = 12; taken && i < bars.size(); ++i)
                    taken = host.stream_advance_time(bars[i].timestamp) && host.stream_push_bar(bars[i]);
                require(taken, std::string(row.name) + ", live: a bar was refused: " + host.last_error());
            } else {
                run_success(host, bars, "60", row.chart);
            }
            std::string named;
            for (const auto& note : warnings(host).elements)
                if (note.at("code").text() == "chart_bars_from_usual_opening")
                    named += note.at("args").at("first_day").text();
            if (named != row.first_day)
                wrong += std::string("\n  ") + row.name + (live ? ", live" : "") + ": expected '" + row.first_day
                    + "', got '" + named + "'";
            if (live) require(host.stream_end(), "the stream did not end: " + host.last_error());
        }
    require(wrong.empty(), "the days that open at another time are not told right:" + wrong);
}

class UnboundQueryHost final : public NativeStrategyHost {
public:
    UnboundQueryHost() {
        // Discard the eager native binding before any run to exercise the
        // reader's empty-slot path without a source adapter.
        execution_consumer_slot_.ptr.reset();
    }
    bool consumer_present() const { return execution_consumer_slot_.ptr != nullptr; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void c_contract() {
#ifdef PINEFORGE_HAS_RUN_WARNINGS_V1
    require(strategy_get_run_warnings(nullptr) == nullptr,
            "NULL handle did not return NULL");
#endif
    UnboundQueryHost unbound;
    require(!unbound.consumer_present(), "query fixture has a consumer");
    expect_count(warnings(unbound), 0);
    require(!unbound.consumer_present(), "warning reader created a consumer");
    SecurityHost host;
    SecurityHost other;
    expect_count(warnings(host), 0);
    const auto bars = tape(24);
    run_success(host, bars);
    const auto first = warnings(host);
    expect_count(first, first.carrier ? 1 : 0);
    expect_count(warnings(other), 0);
#ifdef PINEFORGE_HAS_RUN_WARNINGS_V1
    const char* borrowed = strategy_get_run_warnings(handle(host));
    const std::string saved = borrowed;
    require(std::string(strategy_get_run_warnings(handle(host))) == saved,
            "second read changed the warning string");
    Report report;
    host.fill_report(&report.value);
    require(std::string(borrowed) == saved
                && std::string(strategy_get_run_warnings(handle(host))) == saved,
            "report read invalidated the borrowed warning string");
#endif
    host.requests = {{0, "120"}};
    run_success(host, bars);
    expect_count(warnings(host), 0);
    host.requests = {{0, "75"}};
    run_success(host, bars);
    const auto before_stream = warnings(host);
    expect_count(before_stream, before_stream.carrier ? 1 : 0);
    host.requests = {{0, "120"}};
    require(host.stream_begin(bars.data(), static_cast<int>(bars.size()), "60", "60"),
            "stream reset failed: " + host.last_error());
    expect_count(warnings(host), 0);
    require(host.stream_end(), "reset stream did not end");
}

} // namespace

int main(int argc, char** argv) {
    const std::pair<const char*, void (*)()> cases[] = {
        {"single_site", single_site}, {"multiple", multiple},
        {"same_timeframe", same_timeframe}, {"compatible_calendar", compatible_calendar},
        {"days_over_weeks", days_over_weeks}, {"two_sites", two_sites},
        {"many_bars", many_bars}, {"unchanged_values", unchanged_values},
        {"auxiliary_feed", auxiliary_feed}, {"silent_kinds", silent_kinds},
        {"bars_not_loaded", bars_not_loaded}, {"chosen_bars_not_loaded", chosen_bars_not_loaded},
        {"refused_attempt", refused_attempt}, {"live_stream", live_stream},
        {"session_days", session_days}, {"session_days_each_run", session_days_each_run},
        {"session_days_of_another_symbol", session_days_of_another_symbol},
        {"session_days_live", session_days_live},
        {"outside_hours", [] {
            chart_hours("0930-1600", five_minute_bars(8 * 60, 17 * 60), outside_warning);
        }},
        {"wider_hours", [] {
            chart_hours("0400-2000", five_minute_bars(8 * 60, 17 * 60), "[]");
        }},
        {"inside_hours", [] {
            chart_hours("0930-1600", five_minute_bars(9 * 60 + 30, 15 * 60 + 55), "[]");
        }},
        {"bar_that_reaches_into_the_hours", [] {
            // An hourly bar of 09:00 opens before the hours, although it trades in them. No requested
            // day holds it, so the run says so, also where it is the only such bar.
            auto bars = tape(7);
            for (auto& bar : bars) bar.timestamp += (5 + 9) * hour_ms;
            chart_hours("0930-1600", bars, outside_warning, "60");
        }},
        {"all_hours", [] {
            chart_hours("24x7", five_minute_bars(8 * 60, 17 * 60), "[]");
        }},
        {"break_between_windows", [] {
            // Both windows trade on Monday, but neither includes the noon break.
            chart_hours("0930-1200,1300-1600:23456", five_minute_bars(11 * 60 + 55, 13 * 60),
                        outside_hours_warning("0930-1200,1300-1600:23456"));
        }},
        {"day_not_named", [] {
            // The hours name Tuesday through Friday. These Monday bars are on a day off.
            chart_hours("0930-1600:3456", five_minute_bars(8 * 60, 10 * 60), "[]");
        }},
        {"whole_day_from_evening", [] {
            // Monday's full day ends at 17:00. Tuesday is not named.
            // expectation corrected: the warning -> "[]", because these bars have a day of their own on
            // the chart, and nothing requests one (docs/pages/mtf.md).
            chart_hours("1700-1700:2", five_minute_bars(17 * 60, 18 * 60), "[]");
        }},
        {"daily_hours", [] { chart_hours("0930-1600", tape(3, 24 * hour_ms), "[]", "D"); }},
        {"outside_hours_each_run", outside_hours_each_run},
        {"outside_hours_live", outside_hours_live}, {"outside_hours_left_out", outside_hours_left_out},
        {"days_stamped_at_a_close", days_stamped_at_a_close},
        {"percent_without_step", [] { quantity_step(QtyType::PERCENT_OF_EQUITY, 0, percent_warning); }},
        {"cash_without_step", [] { quantity_step(QtyType::CASH, 0, cash_warning); }},
        {"fractional_step", [] { quantity_step(QtyType::PERCENT_OF_EQUITY, 0.001, "[]"); }},
        {"whole_step", [] { quantity_step(QtyType::CASH, 1, "[]"); }},
        {"fixed_without_step", [] { quantity_step(QtyType::FIXED, 0, "[]"); }},
        {"override_to_percent", [] {
            quantity_override(QtyType::FIXED, QtyType::PERCENT_OF_EQUITY, percent_warning);
        }},
        {"override_to_fixed", [] { quantity_override(QtyType::PERCENT_OF_EQUITY, QtyType::FIXED, "[]"); }},
        {"quantity_step_live", quantity_step_live},
        {"native_without_quantity_step", native_without_quantity_step},
        {"late_ends", late_ends}, {"late_ends_of_another_symbol", late_ends_of_another_symbol},
        {"late_ends_live", late_ends_live}, {"late_ends_chosen", late_ends_chosen},
        {"counted_weekdays", counted_weekdays},
        {"a_date_beside_named_days", a_date_beside_named_days},
        {"days_that_only_the_list_opens_late", days_that_only_the_list_opens_late}, {"c_contract", c_contract},
    };
    int failures = 0;
    bool selected = false;
    for (const auto& row : cases) {
        if (argc == 2 && std::string(argv[1]) != row.first) continue;
        if (argc > 2) break;
        selected = true;
        try {
            row.second();
            std::printf("%s: PASS\n", row.first);
        } catch (const std::exception& error) {
            ++failures;
            std::fprintf(stderr, "%s: %s\n", row.first, error.what());
        }
    }
    if (!selected) {
        std::fprintf(stderr, "expected no argument or one known case name\n");
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
