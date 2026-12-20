// The request data of other symbols through the runtime C ABI (lane XSYM-D):
// strategy_set_symbol_feed, strategy_set_symbol_feed_column,
// strategy_set_symbol_facts and strategy_set_recorded_series, each behind its
// own PINEFORGE_HAS_..._V1 probe, and the recorded-series store the Pine
// source host keeps.
//
//   1. the recorded series: a chart bar whose open has a row reads that row's
//      value exactly; every other chart bar reads na; a key nobody installed
//      fails the read closed, naming the key; n == 0 installs a series that
//      reads na on every bar (a request na throughout records no row);
//   2. the four setters install through the C ABI on a Pine handle: a foreign
//      site then reads the feed's bars, its column and its facts; a feed of
//      n == 0 bars is installed, and its site reads na on every chart bar;
//   3. every argument refusal answers -1 without installing anything, and the
//      validation refusals name their cause in strategy_get_last_error;
//   4. a host with no source layer answers each setter -1;
//   5. strategy_stream_begin fails closed while a symbol feed or a recorded
//      series is installed (the C ABI pin in scripts/check_c_abi_runtime.py),
//      and while a run is in progress every setter answers -1, naming it;
//   6. the symbol overload of register_security_eval cannot be spelled with a
//      literal input_tf in five or six arguments, where it would bind the
//      same-symbol overload instead.
//
// Synthetic values only: no TradingView bar enters the repository.

// Include order is load-bearing: pineforge.h BEFORE engine.hpp keeps the
// per-strategy declarations visible (engine.hpp defines PINEFORGE_NO_STRATEGY_DECLS).
#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#if !defined(PINEFORGE_HAS_SYMBOL_FEED_V1) || !defined(PINEFORGE_HAS_SYMBOL_FEED_COLUMN_V1) \
    || !defined(PINEFORGE_HAS_SYMBOL_FACTS_V1) || !defined(PINEFORGE_HAS_RECORDED_SERIES_V1)
#error "the symbol-data C ABI probes are missing"
#endif
#if PINEFORGE_HAS_SESSION_KIND_V1 != 1
#error "the session kind and trading hours probe is missing"
#endif
#ifndef PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1
#error "the symbol key overload of register_security_eval is missing"
#endif

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;
const char* scenario = "initialization";

#define CHECK(expression)                                                      \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expression)) {                                                   \
            ++failures;                                                        \
            std::printf("FAIL [%s] line %d: %s\n", scenario, __LINE__,         \
                        #expression);                                          \
        }                                                                      \
    } while (false)

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
// Monday 2025-04-07 13:30Z, the NYSE-like session open.
constexpr std::int64_t kFirstOpen = 1744032600000LL;

std::vector<Bar> daily_chart(int n) {
    std::vector<Bar> bars;
    std::int64_t t = kFirstOpen;
    for (int k = 0; bars.size() < static_cast<std::size_t>(n); t += kDay) {
        const std::int64_t days = t / kDay;
        const int weekday = static_cast<int>(((days % 7) + 7 + 3) % 7);  // 0 Monday
        if (weekday >= 5) continue;
        Bar bar{};
        bar.open = 12.0 + 0.1 * k;
        bar.high = bar.open + 0.3;
        bar.low = bar.open - 0.2;
        bar.close = bar.open + 0.05;
        bar.volume = 1000.0 + k;
        bar.timestamp = t;
        bars.push_back(bar);
        ++k;
    }
    return bars;
}

pf_strategy_t handle(BacktestEngine& engine) { return static_cast<void*>(&engine); }

void prime(BacktestEngine& engine) {
    engine.set_syminfo_timezone("America/New_York");
    engine.set_syminfo_session("0930-1600");
    engine.set_syminfo_type("stock");
    engine.set_syminfo_string("tickerid", "TEST:F");
}

const char* kEarnings = "earnings|TEST:F|actual|-|gaps_on|lookahead_off";

// A strategy reading one recorded series per chart bar, and (optionally) one
// foreign site: its close, its column, its type and its declared tick.
class Reader final : public source::PineStrategyHost {
public:
    std::string key = kEarnings;
    bool read_series = true;
    bool foreign = false;
    std::vector<double> series;
    std::vector<double> close, column;
    std::vector<double> requested_ticks, chart_ticks;
    std::vector<std::string> type;
    SymInfo chart_info, requested_info;
    double close_ = na<double>(), column_ = na<double>();
    double requested_tick_ = na<double>();
    std::string type_;
    std::uint64_t data_digest() const { return symbol_data_digest_; }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (foreign) register_security_eval(0, "SYN:US10Y", "D", input_tf_, false, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool) override {
        close_ = bar.close;
        column_ = security_column_value(sec_id, "carry");
        type_ = syminfo_.type;
        requested_info = syminfo_;
        requested_tick_ = syminfo_mintick_;
    }
    void clear_security(int) override { close_ = na<double>(); }
    void on_source_bar(const Bar&) override {
        chart_info = syminfo_;
        if (read_series) series.push_back(recorded_series_value(key));
        close.push_back(close_);
        column.push_back(column_);
        type.push_back(type_);
        requested_ticks.push_back(requested_tick_);
        chart_ticks.push_back(syminfo_mintick_);
    }
};

void supplied_symbol_metadata() {
    scenario = "supplied symbol metadata";
    const auto chart = daily_chart(2);
    const auto run = [&](Reader& reader) {
        prime(reader);
        reader.read_series = false;
        reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
                   MagnifierDistribution::ENDPOINTS);
        CHECK(reader.last_error().empty());
        CHECK(reader.close.size() == chart.size());
        return reader.broker_state_hash();
    };
    Reader empty;
    run(empty);
    CHECK(empty.chart_info.session_kind == "regular");
    CHECK(empty.chart_info.country.empty());
    CHECK(empty.chart_info.session_corrections.empty());
    CHECK(empty.chart_info.session_holidays.empty());

    const auto with_rows = [&](const char* country, bool correction) {
        Reader reader;
        const auto s = handle(reader);
        CHECK(strategy_set_syminfo_string(s, "country", country) == 0);
        if (correction)
            CHECK(strategy_add_syminfo_session_correction(s, 20300102, "0930-1300") == 0);
        CHECK(strategy_add_syminfo_session_holiday(s, 20300103) == 0);
        const auto hash = run(reader);
        CHECK(reader.chart_info.country == country);
        const auto& rows = reader.chart_info.session_corrections;
        CHECK(rows.size() == (correction ? 1u : 0u));
        if (correction && !rows.empty()) {
            CHECK(rows.front().first == 20300102);
            CHECK(rows.front().second == "0930-1300");
        }
        CHECK(reader.chart_info.session_holidays == std::vector<std::int32_t>{20300103});
        return hash;
    };
    const auto supplied = with_rows("XX", true);
    CHECK(supplied != with_rows("YY", true));
    CHECK(supplied != with_rows("XX", false));

    const auto with_point_value = [&](const char* value) {
        Reader reader;
        CHECK(strategy_set_symbol_facts(handle(reader), "SYN:A", "pointvalue", value) == 0);
        return run(reader);
    };
    CHECK(with_point_value("2.5") != with_point_value("8"));

    Reader refused;
    const auto s = handle(refused);
    CHECK(strategy_add_syminfo_session_correction(s, 20300230, "0930-1300") != 0);
    CHECK(strategy_add_syminfo_session_correction(s, 20300102, nullptr) != 0);
    CHECK(strategy_add_syminfo_session_holiday(s, 20300229) != 0);
    run(refused);
    CHECK(refused.chart_info.session_corrections.empty());
    CHECK(refused.chart_info.session_holidays.empty());
}

// ---- 1. the recorded series -------------------------------------------------

void recorded_series_exact_on_event_bars() {
    scenario = "recorded series";
    const std::vector<Bar> chart = daily_chart(10);
    // Three event bars; the rest have no row.
    const std::vector<std::int64_t> open = {chart[2].timestamp, chart[5].timestamp,
                                            chart[9].timestamp};
    const std::vector<double> values = {1.65, -0.003289, 0.14};
    Reader reader;
    prime(reader);
    CHECK(strategy_set_recorded_series(handle(reader), kEarnings, open.data(), values.data(),
                                       static_cast<int>(open.size())) == 0);
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(reader.last_error().empty());
    CHECK(reader.series.size() == chart.size());
    for (std::size_t j = 0; j < reader.series.size(); ++j) {
        if (j == 2) CHECK(reader.series[j] == 1.65);
        else if (j == 5) CHECK(reader.series[j] == -0.003289);
        else if (j == 9) CHECK(reader.series[j] == 0.14);
        else CHECK(std::isnan(reader.series[j]));
    }

    // A key nobody installed fails the read closed, naming it.
    Reader missing;
    prime(missing);
    missing.key = "earnings|TEST:F|estimate|-|gaps_on|lookahead_off";
    CHECK(strategy_set_recorded_series(handle(missing), kEarnings, open.data(), values.data(),
                                       static_cast<int>(open.size())) == 0);
    missing.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
                MagnifierDistribution::ENDPOINTS);
    CHECK(missing.last_error()
          == "request data: no recorded series is installed for key "
             "'earnings|TEST:F|estimate|-|gaps_on|lookahead_off'");

    // n == 0 installs the key with no row -- a request that was na on every
    // chart bar -- replacing the rows before it: every read is na, no failure.
    Reader empty;
    prime(empty);
    CHECK(strategy_set_recorded_series(handle(empty), kEarnings, open.data(), values.data(),
                                       static_cast<int>(open.size())) == 0);
    CHECK(strategy_set_recorded_series(handle(empty), kEarnings, nullptr, nullptr, 0) == 0);
    empty.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
              MagnifierDistribution::ENDPOINTS);
    CHECK(empty.last_error().empty());
    CHECK(empty.series.size() == chart.size());
    for (const double value : empty.series) CHECK(std::isnan(value));

    // Unordered open times are refused by name and install nothing.
    Reader refused;
    const std::vector<std::int64_t> backwards = {open[1], open[0]};
    CHECK(strategy_set_recorded_series(handle(refused), kEarnings, backwards.data(),
                                       values.data(), 2) == -1);
    CHECK(std::string(strategy_get_last_error(handle(refused)))
              .find("chart open times must be strictly increasing") != std::string::npos);
}

// ---- 2. the four setters install through the C ABI ---------------------------

void setters_install_a_foreign_site() {
    scenario = "C ABI setters";
    const std::vector<Bar> chart = daily_chart(6);
    // US10Y-like: opens 23:00Z the evening before its trade date and closes
    // 21:30Z on it, after the chart's 20:00Z close -- seen one day late.
    std::vector<pf_bar_t> bars;
    std::vector<std::int64_t> closes;
    std::vector<double> carry;
    for (std::size_t k = 0; k < chart.size(); ++k) {
        const std::int64_t trade_day = chart[k].timestamp - (13 * kHour + 30 * kMinute);
        pf_bar_t bar{};
        bar.open = 4.2 + 0.01 * static_cast<double>(k);
        bar.high = bar.open + 0.02;
        bar.low = bar.open - 0.02;
        bar.close = bar.open + 0.005;
        bar.volume = std::nan("");
        bar.timestamp = trade_day - kHour;
        bars.push_back(bar);
        closes.push_back(trade_day + 21 * kHour + 30 * kMinute);
        carry.push_back(100.0 + static_cast<double>(k));
    }
    Reader reader;
    prime(reader);
    reader.foreign = true;
    reader.read_series = false;
    reader.set_syminfo_mintick(0.25);
    const pf_strategy_t s = handle(reader);
    CHECK(strategy_set_syminfo_string(s, "country", "XX") == 0);
    CHECK(strategy_add_syminfo_session_correction(s, 20300102, "0930-1300") == 0);
    CHECK(strategy_add_syminfo_session_holiday(s, 20300103) == 0);
    CHECK(strategy_set_symbol_facts(s, "SYN:US10Y", "country", "YY") == 0);
    CHECK(strategy_set_symbol_facts(s, "SYN:US10Y", "session_corrections", "20300104=1000-1200") == 0);
    CHECK(strategy_set_symbol_facts(s, "SYN:US10Y", "session_holidays", "20300105") == 0);
    CHECK(strategy_set_symbol_feed(s, "SYN:US10Y", "1D", bars.data(), closes.data(),
                                   static_cast<int>(bars.size())) == 0);
    CHECK(strategy_set_symbol_feed_column(s, "SYN:US10Y", "D", "carry", carry.data(),
                                          static_cast<int>(carry.size())) == 0);
    CHECK(strategy_set_symbol_facts(s, "SYN:US10Y", "valid", "true") == 0);
    CHECK(strategy_set_symbol_facts(s, "SYN:US10Y", "type", "bond") == 0);
    CHECK(strategy_set_symbol_facts(s, "SYN:US10Y", "mintick", "0.001") == 0);
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(reader.last_error().empty());
    CHECK(reader.close.size() == chart.size());
    CHECK(reader.chart_info.country == "XX");
    CHECK(reader.requested_info.country == "YY");
    CHECK(reader.requested_info.session.empty());
    CHECK(reader.requested_info.session_kind.empty());
    CHECK(reader.chart_info.session_corrections.size() == 1
          && reader.chart_info.session_corrections.front().first == 20300102);
    CHECK(reader.requested_info.session_corrections.size() == 1
          && reader.requested_info.session_corrections.front().first == 20300104
          && reader.requested_info.session_corrections.front().second == "1000-1200");
    CHECK(reader.chart_info.session_holidays == std::vector<std::int32_t>{20300103});
    CHECK(reader.requested_info.session_holidays == std::vector<std::int32_t>{20300105});
    for (std::size_t j = 0; j < reader.close.size(); ++j) {
        CHECK(reader.chart_ticks[j] == 0.25);
        // Derived, not measured. expectation corrected: one -> two blank
        // reads, because the first row opens before midnight UTC.
        if (j < 2) {
            CHECK(std::isnan(reader.close[j]));
            CHECK(std::isnan(reader.column[j]));
            continue;
        }
        CHECK(reader.close[j] == bars[j - 1].close);
        CHECK(reader.column[j] == carry[j - 1]);
        CHECK(reader.type[j] == "bond");
        CHECK(reader.requested_ticks[j] == 0.001);
    }

    // A symbol with no bars over the run: a feed of n == 0 is installed (a
    // feed file with a header only), so its site reads na on every chart bar
    // and the run does not fail as unfed; its column is the empty one.
    Reader barren;
    prime(barren);
    barren.foreign = true;
    barren.read_series = false;
    const pf_strategy_t b = handle(barren);
    CHECK(strategy_set_symbol_feed(b, "SYN:US10Y", "1D", bars.data(), closes.data(),
                                   static_cast<int>(bars.size())) == 0);
    CHECK(strategy_set_symbol_feed(b, "SYN:US10Y", "D", nullptr, nullptr, 0) == 0);
    CHECK(strategy_set_symbol_feed_column(b, "SYN:US10Y", "D", "carry", nullptr, 0) == 0);
    CHECK(strategy_set_symbol_facts(b, "SYN:US10Y", "valid", "true") == 0);
    barren.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(barren.last_error().empty());
    CHECK(barren.close.size() == chart.size());
    for (std::size_t j = 0; j < barren.close.size(); ++j) {
        CHECK(std::isnan(barren.close[j]));
        CHECK(std::isnan(barren.column[j]));
    }
}

void session_fact_hashes() {
    scenario = "optional session facts and run identity";
    const auto chart = daily_chart(2);
    const auto hash = [&](const char* kind, const char* hours) {
        Reader reader;
        prime(reader);
        reader.read_series = false;
        const auto s = handle(reader);
        if (kind) CHECK(strategy_set_syminfo_string(s, "session_kind", kind) == 0);
        CHECK(strategy_set_symbol_facts(s, "SYN:A", "session", "regular") == 0);
        if (hours) CHECK(strategy_set_symbol_facts(s, "SYN:A", "trading_hours", hours) == 0);
        reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
                   MagnifierDistribution::ENDPOINTS);
        CHECK(reader.last_error().empty());
        if (!hours) {
            // The original request digest for one session fact, no feeds or recordings.
            BrokerStateHashSink legacy;
            legacy.u(0); legacy.u(1);
            legacy.s("SYN:A"); legacy.s(""); legacy.b(false);
            legacy.s(""); legacy.s(""); legacy.s("regular"); legacy.s("");
            legacy.d(na<double>()); legacy.u(0);
            CHECK(reader.data_digest() == legacy.h);
        }
        return reader.broker_state_hash();
    };
    const auto original = hash(nullptr, nullptr);
    CHECK(original == hash("regular", nullptr));
    CHECK(original != hash("extended", nullptr));
    const auto evening = hash(nullptr, "1700-1600");
    CHECK(original != evening);
    CHECK(evening != hash(nullptr, "24x7"));
}

struct SessionReader final : source::PineStrategyHost {
    std::string chart_hours;
    std::string requested_hours;
    std::string requested_kind;
    ta::VWAP vwap;
    std::vector<double> values;
    int own_bars = 0;
    int chart_bars = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false);
        register_security_eval(1, "SYN:A", "60", input_tf_, false, false, false);
    }
    void check_chart() const {
        CHECK(syminfo_.session == chart_hours);
        CHECK(syminfo_.session_kind == "extended");
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (id == 0) {
            check_chart();
            ++own_bars;
            return;
        }
        CHECK(syminfo_.session == requested_hours);
        CHECK(syminfo_.session_kind == requested_kind);
        values.push_back(vwap.compute(bar.close, bar.volume, bar.timestamp,
                                      syminfo_.timezone, syminfo_.session));
    }
    void on_source_bar(const Bar&) override {
        check_chart();
        ++chart_bars;
    }
};

void requested_trading_hours() {
    const auto check = [](const char* chart_hours, const char* zone, const char* kind, const char* hours,
                          const std::vector<std::int64_t>& opens, const std::vector<double>& want) {
        SessionReader reader;
        const auto s = handle(reader);
        reader.chart_hours = chart_hours;
        reader.requested_kind = kind ? kind : "";
        reader.requested_hours = hours ? hours : reader.requested_kind;
        strategy_set_syminfo_session(s, chart_hours);
        CHECK(strategy_set_syminfo_string(s, "session_kind", "extended") == 0);
        CHECK(strategy_set_syminfo_string(s, "session_kind", "overnight") == -1);
        if (zone) CHECK(strategy_set_symbol_facts(s, "SYN:A", "timezone", zone) == 0);
        if (kind) CHECK(strategy_set_symbol_facts(s, "SYN:A", "session", kind) == 0);
        if (hours) {
            CHECK(strategy_set_symbol_facts(s, "SYN:A", "trading_hours", hours) == 0);
            CHECK(strategy_set_symbol_facts(s, "SYN:A", "trading_hours", "2500-1600") == -1);
            CHECK(std::string(strategy_get_last_error(s)) ==
                  "strategy_set_symbol_facts: invalid trading_hours '2500-1600'");
            CHECK(std::string(strategy_get_last_error_code(s)) == "symbol_metadata_rejected");
        }

        std::vector<pf_bar_t> bars;
        std::vector<std::int64_t> closes;
        for (const auto t : opens) {
            const double price = 2.0 + 4.0 * static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, t});
            closes.push_back(t + kHour);
        }
        CHECK(strategy_set_symbol_feed(s, "SYN:A", "60", bars.data(), closes.data(),
                                       static_cast<int>(bars.size())) == 0);
        std::vector<Bar> chart;
        for (auto t = opens.front(); t < closes.back() + kHour; t += 15 * kMinute)
            chart.push_back({1, 1, 1, 1, 1, t});
        reader.run(chart.data(), static_cast<int>(chart.size()), "15", "15", false, 4,
                   MagnifierDistribution::ENDPOINTS);
        CHECK(reader.last_error().empty());
        CHECK(reader.chart_bars == static_cast<int>(chart.size()));
        CHECK(reader.own_bars > 0);
        CHECK(reader.values == want);
    };

    // On March 8 and 9 the local 17:00 opens are 22:00 and 21:00 UTC.
    // Local midnight falls seven hours after each open.
    constexpr std::int64_t first = 1741471200000LL;  // 2025-03-08 22:00 UTC
    constexpr std::int64_t second = first + 23 * kHour;
    const std::vector<std::int64_t> opens{
        first - 2 * kHour, first, first + 7 * kHour, first + 10 * kHour,
        second - 2 * kHour, second, second + 7 * kHour};
    scenario = "evening open across daylight saving time";
    check("24x7", "America/New_York", "regular", "1700-1600", opens, {2, 6, 8, 10, 12, 22, 24});
    scenario = "kind alone keeps the local midnight restart";
    check("24x7", "America/New_York", "regular", nullptr, opens, {2, 4, 10, 12, 14, 16, 26});

    scenario = "all-day request on a daytime chart";
    const auto midnight = kFirstOpen + 30 * kMinute;  // 14:00 UTC
    check("0900-1600", "UTC+10", nullptr, "24x7", {midnight - kHour, midnight}, {2, 6});
    scenario = "unreported hours and kind stay empty";
    check("24x7", nullptr, nullptr, nullptr, {first + kHour, first + 2 * kHour}, {2, 6});
}

void requested_day_changes() {
    struct ChangeReader final : source::PineStrategyHost {
        std::int64_t previous = 0;
        std::vector<bool> requested, requested_utc, chart, chart_utc;
        std::size_t first_count = 0;

        void configure_security_evaluators() override {
            register_security_eval(0, "SYN:A", "60", input_tf_, false, false, false);
        }
        void evaluate_security(int, const Bar& bar, bool) override {
            requested.push_back(tf_change(previous, bar.timestamp, "1D", syminfo_.timezone, syminfo_.session));
            requested_utc.push_back(tf_change(previous, bar.timestamp, "1D"));
            previous = bar.timestamp;
        }
        void on_source_bar(const Bar& bar) override {
            if (chart.empty()) first_count = requested.size();
            chart.push_back(tf_change(prev_bar_timestamp_, bar.timestamp, "1D", syminfo_.timezone, syminfo_.session));
            chart_utc.push_back(tf_change(prev_bar_timestamp_, bar.timestamp, "1D"));
        }
    };

    constexpr auto monday = kFirstOpen / kDay * kDay + 7 * kDay;
    constexpr auto sunday = monday - kDay;
    const Bar weeks[] = {{1, 1, 1, 1, 1, monday - 7 * kDay}, {1, 1, 1, 1, 1, monday}};
    const Bar hours[] = {{1, 1, 1, 1, 1, sunday - kHour}, {1, 1, 1, 1, 1, sunday},
                         {1, 1, 1, 1, 1, monday - kHour}, {1, 1, 1, 1, 1, monday}};
    const std::int64_t closes[] = {sunday, sunday + kHour, monday, monday + kHour};
    std::string dates;
    for (auto open = sunday - kDay; open <= monday; open += kDay)
        dates += std::to_string(open) + "," + std::to_string(open + kDay) + "\n";

    for (bool listed : {false, true}) {
        scenario = listed ? "requested day change with day list" : "requested day change without day list";
        ChangeReader reader;
        reader.set_syminfo_timezone("UTC");
        reader.set_syminfo_session("24x7");
        if (!reader.set_symbol_facts("SYN:A", "timezone", "UTC")
            || !reader.set_symbol_facts("SYN:A", "session", "24x7")
            || (listed && !reader.set_symbol_facts("SYN:A", "session_calendar", dates))
            || !reader.set_symbol_feed("SYN:A", "60", hours, closes, 4)) {
            std::fprintf(stderr, "NOT COMPARED [%s]: expected accepted feed and facts, got '%s'\n",
                         scenario, reader.last_error().c_str());
            ++failures;
            continue;
        }
        reader.run(weeks, 2, "W", "W");
        if (reader.last_run_status() || !reader.last_error().empty() || reader.chart.size() != 2
            || reader.first_count != 3 || reader.requested.size() != 4) {
            std::fprintf(stderr, "NOT COMPARED [%s]: want status 0, no error, 2 weeks, 3 then 4 hours;"
                         " got %d, '%s', %zu, %zu then %zu\n", scenario, reader.last_run_status(),
                         reader.last_error().c_str(), reader.chart.size(), reader.first_count, reader.requested.size());
            ++failures;
            continue;
        }
        // Week one: Sat 23 has no predecessor; Sun 00 starts Sunday; Sun 23 is still Sunday.
        // Week two: Mon 00 follows Sun 23, so it starts a new day under either UTC clock.
        const std::vector<bool> expected{false, true, false, true};
        CHECK(reader.requested == expected);
        CHECK(reader.requested_utc == expected);
        // The first chart bar has no predecessor; the next Monday is seven days later.
        CHECK(reader.chart == std::vector<bool>({false, true}));
        CHECK(reader.chart_utc == std::vector<bool>({false, true}));
    }
}

struct PointValueReader final : source::PineStrategyHost {
    struct Site {
        const char* symbol;
        const char* timeframe;
        double expected;
        double value = 0.0;  // Neither a valid fact nor na: a missed read must fail.
        bool read = false;
    };
    std::vector<Site> sites;
    std::size_t chart_bars = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const auto& site : sites)
            register_security_eval(id++, site.symbol, site.timeframe, input_tf_, false, false, false);
    }
    void evaluate_security(int sec_id, const Bar&, bool) override {
        sites.at(sec_id).value = syminfo_.pointvalue;
        sites.at(sec_id).read = true;
    }
    void on_source_bar(const Bar&) override {
        ++chart_bars;
        CHECK(syminfo_.pointvalue == 64.0);
        for (const auto& site : sites) {
            // Derived, not measured: the day and the week that were already open
            // are left out. The next day has closed by the second chart bar,
            // the next week by the sixth.
            const std::size_t first = std::string(site.timeframe) == "1D" ? 2 : 6;
            CHECK(site.read == (chart_bars >= first));
            if (!site.read) continue;
            if (std::isnan(site.expected)) CHECK(std::isnan(site.value));
            else CHECK(site.value == site.expected);
        }
    }
};

void requested_point_values() {
    scenario = "requested point values";
    PointValueReader reader;
    prime(reader);
    const pf_strategy_t s = handle(reader);
    strategy_set_syminfo_pointvalue(s, 64.0);
    const auto chart = daily_chart(8);
    const std::pair<const char*, double> symbols[] = {
        {"SYN:A", 2.5}, {"SYN:B", 8.0}, {"SYN:C", 0.125}, {"SYN:D", na<double>()}};
    for (const auto& [key, value] : symbols) {
        CHECK(strategy_set_symbol_facts(s, key, "mintick", "0.01") == 0);
        if (!std::isnan(value))
            CHECK(strategy_set_symbol_facts(s, key, "pointvalue", std::to_string(value).c_str()) == 0);
    }
    // Both feeds have a closed bar at the first chart open. It opened before the
    // start date, so each site begins with the next bar of its own feed.
    const std::pair<const char*, std::int64_t> frames[] = {{"1D", kDay}, {"1W", 7 * kDay}};
    for (const auto& [tf, span] : frames) {
        std::vector<pf_bar_t> bars;
        std::vector<std::int64_t> closes;
        for (auto t = kFirstOpen; t <= chart.back().timestamp; t += span) {
            bars.push_back(pf_bar_t{3.0, 4.0, 2.0, 3.5, 9.0, t - span});
            closes.push_back(t);
        }
        for (const auto& [key, value] : symbols) {
            CHECK(strategy_set_symbol_feed(s, key, tf, bars.data(), closes.data(),
                                           static_cast<int>(bars.size())) == 0);
            reader.sites.push_back({key, tf, value});
        }
    }
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(reader.last_error().empty());
    CHECK(reader.chart_bars == chart.size());
    for (const auto& site : reader.sites) CHECK(site.read);
}

// ---- 3. argument refusals ------------------------------------------------

void argument_refusals() {
    scenario = "argument refusals";
    Reader reader;
    const pf_strategy_t s = handle(reader);
    pf_bar_t bar{1.0, 1.0, 1.0, 1.0, 0.0, kFirstOpen};
    const std::int64_t close = kFirstOpen + kHour;
    const double value = 1.0;
    CHECK(strategy_set_symbol_feed(nullptr, "K", "15", &bar, &close, 1) == -1);
    CHECK(strategy_set_symbol_feed(s, nullptr, "15", &bar, &close, 1) == -1);
    CHECK(strategy_set_symbol_feed(s, "K", nullptr, &bar, &close, 1) == -1);
    CHECK(strategy_set_symbol_feed(s, "K", "15", nullptr, &close, 1) == -1);
    CHECK(strategy_set_symbol_feed(s, "K", "15", &bar, nullptr, 1) == -1);
    CHECK(strategy_set_symbol_feed(s, "K", "15", &bar, &close, -1) == -1);
    CHECK(strategy_set_symbol_feed(s, "", "15", &bar, &close, 1) == -1);
    CHECK(std::string(strategy_get_last_error(s)) == "strategy_set_symbol_feed: empty symbol key");
    CHECK(strategy_set_symbol_feed_column(nullptr, "K", "15", "c", &value, 1) == -1);
    CHECK(strategy_set_symbol_feed_column(s, "K", "15", nullptr, &value, 1) == -1);
    CHECK(strategy_set_symbol_feed_column(s, "K", "15", "c", &value, 1) == -1);
    CHECK(std::string(strategy_get_last_error(s)).find("no feed is installed") != std::string::npos);
    // A column name the kernel would refuse at the next begin is refused here,
    // by name, and installs nothing.
    {
        Reader named;
        const pf_strategy_t h = handle(named);
        CHECK(strategy_set_symbol_feed(h, "K", "15", &bar, &close, 1) == 0);
        CHECK(strategy_set_symbol_feed_column(h, "K", "15", "\xff", &value, 1) == -1);
        CHECK(std::string(strategy_get_last_error(h))
                  .find("strategy_set_symbol_feed_column: column '\xff' refused (NativeRunSpecError")
              == 0);
        CHECK(strategy_set_symbol_feed_column(h, "K", "15", "c", &value, 1) == 0);
    }
    CHECK(strategy_set_symbol_facts(nullptr, "K", "type", "index") == -1);
    CHECK(strategy_set_symbol_facts(s, "K", nullptr, "index") == -1);
    CHECK(strategy_set_symbol_facts(s, "K", "type", nullptr) == -1);
    CHECK(strategy_set_symbol_facts(s, "K", "mintick", "0") == -1);
    CHECK(strategy_set_symbol_facts(s, "K", "mintick", "0.01x") == -1);
    for (const char* bad : {"0", "-2", "inf", "text"}) {
        CHECK(strategy_set_symbol_facts(s, "K", "pointvalue", bad) == -1);
        CHECK(std::string(strategy_get_last_error(s))
              == std::string("strategy_set_symbol_facts: pointvalue must be a positive decimal, got '")
                     + bad + "'");
        CHECK(std::string(strategy_get_last_error_code(s)) == "symbol_metadata_rejected");
        CHECK(std::string(strategy_get_last_error_args(s)) == R"({"field":"point_value"})");
    }
    CHECK(strategy_set_recorded_series(nullptr, kEarnings, &close, &value, 1) == -1);
    CHECK(strategy_set_recorded_series(s, nullptr, &close, &value, 1) == -1);
    CHECK(strategy_set_recorded_series(s, kEarnings, nullptr, &value, 1) == -1);
    CHECK(strategy_set_recorded_series(s, kEarnings, &close, nullptr, 1) == -1);
    CHECK(strategy_set_recorded_series(s, kEarnings, &close, &value, -1) == -1);
    // Nothing above installed anything: a run reading the key fails closed.
    const std::vector<Bar> chart = daily_chart(3);
    prime(reader);
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(reader.last_error().find("no recorded series is installed") != std::string::npos);
}

// ---- 4. a host with no source layer --------------------------------------

class BareHost final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

void bare_host_answers_minus_one() {
    scenario = "bare host";
    BareHost host;
    const pf_strategy_t s = handle(host);
    pf_bar_t bar{1.0, 1.0, 1.0, 1.0, 0.0, kFirstOpen};
    const std::int64_t close = kFirstOpen + kHour;
    const double value = 1.0;
    CHECK(strategy_set_symbol_feed(s, "K", "60", &bar, &close, 1) == -1);
    CHECK(strategy_set_symbol_feed_column(s, "K", "60", "c", &value, 1) == -1);
    CHECK(strategy_set_symbol_facts(s, "K", "type", "index") == -1);
    CHECK(strategy_set_recorded_series(s, kEarnings, &close, &value, 1) == -1);
}

// ---- 5. streams refuse installed request data ---------------------------

void streams_refuse_request_data() {
    scenario = "stream refusal";
    const std::vector<Bar> chart = daily_chart(4);
    std::vector<pf_bar_t> warmup;
    for (const Bar& bar : chart)
        warmup.push_back(pf_bar_t{bar.open, bar.high, bar.low, bar.close, bar.volume, bar.timestamp});
    const std::string refusal =
        "request.security symbol feeds and recorded request series support historical runs only";
    {
        Reader reader;
        prime(reader);
        reader.read_series = false;
        const std::int64_t open = chart[1].timestamp;
        const double value = 2.0;
        CHECK(strategy_set_recorded_series(handle(reader), kEarnings, &open, &value, 1) == 0);
        CHECK(strategy_stream_begin(handle(reader), warmup.data(), static_cast<int>(warmup.size()),
                                    "D", "D") != 0);
        CHECK(std::string(strategy_get_last_error(handle(reader))) == refusal);
    }
    {
        Reader reader;
        prime(reader);
        reader.read_series = false;
        pf_bar_t bar{4.2, 4.3, 4.1, 4.25, 0.0, chart[0].timestamp - 15 * kHour};
        const std::int64_t close = chart[0].timestamp - kHour;
        CHECK(strategy_set_symbol_feed(handle(reader), "SYN:US10Y", "D", &bar, &close, 1) == 0);
        CHECK(strategy_stream_begin(handle(reader), warmup.data(), static_cast<int>(warmup.size()),
                                    "D", "D") != 0);
        CHECK(std::string(strategy_get_last_error(handle(reader))) == refusal);
    }
    {
        // With nothing installed the same stream begins; while it runs, every
        // setter answers -1, naming the run, and installs nothing.
        Reader reader;
        prime(reader);
        reader.read_series = false;
        const pf_strategy_t s = handle(reader);
        CHECK(strategy_stream_begin(s, warmup.data(), static_cast<int>(warmup.size()),
                                    "D", "D") == 0);
        CHECK(reader.native_state().kind == NativeLifecycleKind::Running);
        const std::string running =
            "a run is in progress; request data is installed before a run begins";
        pf_bar_t bar{4.2, 4.3, 4.1, 4.25, 0.0, chart[0].timestamp - 15 * kHour};
        const std::int64_t close = chart[0].timestamp - kHour;
        const std::int64_t open = chart[1].timestamp;
        const double value = 2.0;
        CHECK(strategy_set_symbol_feed(s, "SYN:US10Y", "D", &bar, &close, 1) == -1);
        CHECK(std::string(strategy_get_last_error(s)) == "strategy_set_symbol_feed: " + running);
        CHECK(strategy_set_symbol_feed_column(s, "SYN:US10Y", "D", "c", &value, 1) == -1);
        CHECK(std::string(strategy_get_last_error(s))
              == "strategy_set_symbol_feed_column: " + running);
        CHECK(strategy_set_symbol_facts(s, "SYN:US10Y", "type", "bond") == -1);
        CHECK(std::string(strategy_get_last_error(s)) == "strategy_set_symbol_facts: " + running);
        CHECK(strategy_set_recorded_series(s, kEarnings, &open, &value, 1) == -1);
        CHECK(std::string(strategy_get_last_error(s))
              == "strategy_set_recorded_series: " + running);
    }
}

// ---- 6. the symbol overload's literal trap --------------------------------

// Binds<Host, T> answers whether the symbol overload, called on a Host with
// its input_tf spelled as a T in five arguments, compiles (a member, so the
// protected overload is in reach). A literal would otherwise bind the
// same-symbol overload (const char* converts to bool, a standard conversion,
// ahead of std::string's user-defined one) and read "SYN:US10Y" as the
// requested timeframe; the host deletes that spelling.
struct OverloadProbe : source::PineStrategyHost {
    template <typename Host, typename T, typename = void>
    struct Binds : std::false_type {};
    template <typename Host, typename T>
    struct Binds<Host, T, std::void_t<decltype(std::declval<Host&>().register_security_eval(
                              0, "SYN:US10Y", "D", std::declval<T>(), false))>>
        : std::true_type {};
};
static_assert(!OverloadProbe::Binds<OverloadProbe, const char (&)[2]>::value,
              "a literal input_tf must not bind the same-symbol overload");
static_assert(!OverloadProbe::Binds<OverloadProbe, const char*>::value,
              "a C string input_tf must not bind the same-symbol overload");
static_assert(OverloadProbe::Binds<OverloadProbe, const std::string&>::value,
              "a std::string input_tf binds the symbol overload");

}  // namespace

int main() {
    supplied_symbol_metadata();
    recorded_series_exact_on_event_bars();
    setters_install_a_foreign_site();
    session_fact_hashes();
    requested_trading_hours();
    requested_day_changes();
    requested_point_values();
    argument_refusals();
    bare_host_answers_minus_one();
    streams_refuse_request_data();
    std::printf("test_symbol_request_data: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
