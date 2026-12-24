// The kernel/adapter twin of tests/test_native_instrument_feed.cpp (lane
// XSYM-D): the same synthetic charts and foreign feeds, once through a bare
// kernel host declaring InstrumentFeed series, once through the Pine source
// host whose request sites of another symbol are registered with the symbol
// key overload of register_security_eval, in the shape codegen emits
// (_eval_security_N writes _req_sec_N, the body reads it, clear_security
// blanks it). Every chart bar's value is compared field by field:
//   * the chart sees the kernel's visible bar when that bar opened in
//     range, with the same time, time_close and close;
//   * bar_index and [1] count only eligible requested bars;
//   * gaps_on reads na when no eligible bar arrives;
//   * inside the payload syminfo.* is the symbol's facts, and the chart's
//     again in the body.
// Then the adapter's own rules: a same-symbol site beside a foreign one (on
// the kernel's drive and on the adapter's), ignore_invalid_symbol, the
// fail-closed refusals (no feed, an invalid symbol), the stream refusal, the
// broker hash and a chart cut from finer bars.

#include "native_instrument_feed_fixture.hpp"

#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace instrument_fixture;

struct SiteSpec {
    int sec_id = 0;
    std::string symbol;     // empty: a same-symbol site
    std::string tf;
    bool lookahead = false;
    bool gaps = false;
    bool ignore_invalid = false;
};

// One chart bar's reading of one site, as the generated body sees it.
struct Row {
    double time = na<double>();
    double time_close = na<double>();
    double close = na<double>();
    double bar_index = na<double>();
    double close1 = na<double>();       // close[1] inside the payload
    double time1 = na<double>();        // time[1] inside the payload
    double time_close1 = na<double>();  // time_close[1] inside the payload
    double column = na<double>();       // the fp_delta column of the context bar
};

// The generated shape: one _req_sec value set per site, history series per
// site for the [1] reads, clear_security blanking the values and clearing the
// history exactly as codegen's clear_security does.
class ForeignShape final : public source::PineStrategyHost {
public:
    std::vector<SiteSpec> sites;
    std::map<int, Row> value;
    std::map<int, Series<double>> hist_close, hist_time, hist_time_close;
    std::vector<std::map<int, Row>> rows;
    std::vector<std::int64_t> chart_stamps;
    // What the payload saw of syminfo, and what the body sees after it.
    std::map<int, std::string> payload_tickerid, payload_type, payload_timezone;
    std::map<int, double> payload_mintick;
    std::vector<std::string> body_tickerid;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        value.clear();
        hist_close.clear();
        hist_time.clear();
        hist_time_close.clear();
        for (const auto& site : sites) {
            if (site.symbol.empty()) {
                register_security_eval(site.sec_id, site.tf, input_tf_, site.lookahead, site.gaps);
            } else {
                register_security_eval(site.sec_id, site.symbol, site.tf, input_tf_,
                                       site.lookahead, site.gaps, site.ignore_invalid);
            }
            value[site.sec_id] = Row{};
        }
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        Row& row = value[sec_id];
        row.time = static_cast<double>(bar.timestamp);
        row.time_close = static_cast<double>(time_close());
        row.close = bar.close;
        row.bar_index = pine_bar_index();
        row.close1 = hist_close[sec_id][0];
        row.time1 = hist_time[sec_id][0];
        row.time_close1 = hist_time_close[sec_id][0];
        row.column = security_column_value(sec_id, "fp_delta");
        payload_tickerid[sec_id] = syminfo_.tickerid;
        payload_type[sec_id] = syminfo_.type;
        payload_timezone[sec_id] = syminfo_.timezone;
        payload_mintick[sec_id] = syminfo_.mintick;
        if (is_complete) {
            hist_close[sec_id].push(bar.close);
            hist_time[sec_id].push(static_cast<double>(bar.timestamp));
            hist_time_close[sec_id].push(static_cast<double>(time_close()));
        }
    }
    void clear_security(int sec_id) override {
        value[sec_id] = Row{};
        hist_close[sec_id].clear();
        hist_time[sec_id].clear();
        hist_time_close[sec_id].clear();
    }
    void on_source_bar(const Bar& bar) override {
        rows.push_back(value);
        chart_stamps.push_back(bar.timestamp);
        body_tickerid.push_back(syminfo_.tickerid);
    }
};

void prime_chart(ForeignShape& pine, const NativeRunSpec& spec) {
    pine.set_syminfo_timezone(spec.timezone);
    pine.set_syminfo_session(spec.session);
    pine.set_syminfo_type(spec.type);
    pine.set_syminfo_string("tickerid", spec.tickerid);
    pine.set_syminfo_string("ticker", spec.ticker);
}

bool install(ForeignShape& pine, const NativeInstrumentFeed& feed) {
    const bool ok = pine.set_symbol_feed(feed.instrument, feed.tf, feed.bars.data(),
                                         feed.close_ms.data(),
                                         static_cast<int>(feed.bars.size()));
    for (const auto& column : feed.columns) {
        if (!pine.set_symbol_feed_column(feed.instrument, feed.tf, column.name,
                                         column.values.data(),
                                         static_cast<int>(column.values.size())))
            return false;
    }
    return ok;
}

bool run_pine(ForeignShape& pine, const NativeRunSpec& spec, const std::vector<Bar>& chart) {
    pine.run(chart.data(), static_cast<int>(chart.size()), spec.input_tf, spec.script_tf, false,
             4, MagnifierDistribution::ENDPOINTS);
    if (!pine.last_error().empty()) {
        std::printf("NOT COMPARED [%s]: expected completed run, pine error: %s\n",
                    scenario, pine.last_error().c_str());
        CHECK(pine.last_error().empty());
        return false;
    }
    if (chart.empty() || pine.rows.size() != chart.size()) {
        std::printf("NOT COMPARED [%s]: chart=%zu pine=%zu; need one row per input bar\n",
                    scenario, chart.size(), pine.rows.size());
        CHECK(!chart.empty() && pine.rows.size() == chart.size());
        return false;
    }
    for (std::size_t j = 0; j < chart.size(); ++j) {
        if (pine.chart_stamps[j] != chart[j].timestamp) {
            std::printf("NOT COMPARED [%s]: bar=%zu chart=%lld pine=%lld\n", scenario, j,
                        static_cast<long long>(chart[j].timestamp),
                        static_cast<long long>(pine.chart_stamps[j]));
            CHECK(pine.chart_stamps[j] == chart[j].timestamp);
            return false;
        }
    }
    return true;
}

bool same_value(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    return a == b;
}

// Row j of the adapter against the kernel's reading of chart bar j.
void check_rows(const ForeignShape& pine, int sec_id, const InstrumentHost& kernel,
                std::size_t series, const NativeInstrumentFeed& feed, bool with_history,
                std::int64_t first = 0) {
    if (pine.rows.size() != kernel.reads.size()) {
        std::printf("NOT COMPARED [%s]: pine=%zu kernel=%zu chart rows\n",
                    scenario, pine.rows.size(), kernel.reads.size());
        CHECK(pine.rows.size() == kernel.reads.size());
        return;
    }
    int mismatches = 0;
    for (std::size_t j = 0; j < pine.rows.size(); ++j) {
        if (pine.chart_stamps[j] != kernel.reads[j].chart_open) {
            std::printf("NOT COMPARED [%s]: bar=%zu pine=%lld kernel=%lld\n", scenario, j,
                        static_cast<long long>(pine.chart_stamps[j]),
                        static_cast<long long>(kernel.reads[j].chart_open));
            CHECK(pine.chart_stamps[j] == kernel.reads[j].chart_open);
            return;
        }
        const Row& got = pine.rows[j].at(sec_id);
        const auto& visible = kernel.reads[j].visible[series];
        Row want;
        if (visible && kernel.reads[j].index[series] >= first) {
            const auto i = static_cast<std::size_t>(kernel.reads[j].index[series]);
            want.time = static_cast<double>(feed.bars[i].timestamp);
            want.time_close = static_cast<double>(feed.close_ms[i]);
            want.close = feed.bars[i].close;
            want.bar_index = static_cast<double>(kernel.reads[j].index[series] - first);
            if (with_history && kernel.reads[j].index[series] > first) {
                want.close1 = feed.bars[i - 1].close;
                want.time1 = static_cast<double>(feed.bars[i - 1].timestamp);
                want.time_close1 = static_cast<double>(feed.close_ms[i - 1]);
            }
            if (!feed.columns.empty()) want.column = feed.columns[0].values[i];
        }
        const bool equal = same_value(got.time, want.time)
            && same_value(got.time_close, want.time_close) && same_value(got.close, want.close)
            && same_value(got.bar_index, want.bar_index)
            && (!with_history
                || (same_value(got.close1, want.close1) && same_value(got.time1, want.time1)
                    && same_value(got.time_close1, want.time_close1)))
            && (feed.columns.empty() || same_value(got.column, want.column));
        if (!equal && mismatches++ < 3) {
            std::printf("  chart bar %zu sec %d: got t %.0f tc %.0f c %.6g bi %.0f c1 %.6g; "
                        "want t %.0f tc %.0f c %.6g bi %.0f c1 %.6g\n",
                        j, sec_id, got.time, got.time_close, got.close, got.bar_index,
                        got.close1, want.time, want.time_close, want.close, want.bar_index,
                        want.close1);
        }
        CHECK(equal);
    }
}

// ---- 1. a foreign session that differs from the chart's -------------------

void twin_foreign_session() {
    scenario = "twin: F-15-like chart <- DXY-like 23h feed";
    const std::vector<std::int64_t> days = {monday(), monday() + kDay};
    const std::vector<Bar> chart = nyse_quarter_chart(days);
    NativeInstrumentFeed feed = dxy_like_quarter_feed(monday(), monday() + 2 * kDay);
    NativeInstrumentColumn delta{"fp_delta", {}};
    for (std::size_t i = 0; i < feed.bars.size(); ++i)
        delta.values.push_back(3.0 * static_cast<double>(i) - 50.0);
    feed.columns.push_back(delta);
    NativeRunSpec spec = nyse_spec("twin-session", "15");
    spec.instrument_feeds.push_back(feed);
    spec.subscriptions.push_back(instrument_series(feed));
    InstrumentHost kernel;
    if (!run_batch(kernel, spec, chart)) return;

    ForeignShape pine;
    prime_chart(pine, spec);
    pine.sites = {{0, "SYN:DXY", "15", false, false, false}};
    CHECK(install(pine, feed));
    CHECK(pine.set_symbol_facts("SYN:DXY", "canonical", "SYN:DXY"));
    CHECK(pine.set_symbol_facts("SYN:DXY", "valid", "true"));
    CHECK(pine.set_symbol_facts("SYN:DXY", "type", "index"));
    CHECK(pine.set_symbol_facts("SYN:DXY", "timezone", "America/New_York"));
    CHECK(pine.set_symbol_facts("SYN:DXY", "session_kind", "regular"));
    CHECK(pine.set_symbol_facts("SYN:DXY", "currency", "USD"));
    CHECK(pine.set_symbol_facts("SYN:DXY", "mintick", "0.001"));
    if (!run_pine(pine, spec, chart)) return;
    check_rows(pine, 0, kernel, 0, feed, true);
    // The report's pin through the adapter: the first chart bar reads the
    // context's bar 54, closed with the chart bar at 13:45Z.
    CHECK(!pine.rows.empty() && pine.rows[0].at(0).bar_index == 54.0);
    CHECK(!pine.rows.empty()
          && pine.rows[0].at(0).time_close
              == static_cast<double>(monday() + 13 * kHour + 45 * kMinute));
    // syminfo inside the payload is the symbol's; in the body, the chart's.
    CHECK(pine.payload_tickerid[0] == "SYN:DXY");
    CHECK(pine.payload_type[0] == "index");
    CHECK(pine.payload_timezone[0] == "America/New_York");
    CHECK(same(pine.payload_mintick[0], 0.001));
    for (const auto& tickerid : pine.body_tickerid) CHECK(tickerid == "TEST:F");
    // The run holds the feed; the adapter merges it without a kernel series.
    const auto view = pine.native_state();
    CHECK(view.spec != nullptr && view.spec->instrument_feeds.size() == 1
          && view.spec->subscriptions.empty());
}

// ---- 2. a daily foreign close after the chart's close ---------------------

void twin_daily_late() {
    scenario = "twin: F-1D-like chart <- US10Y-like daily feed";
    const std::vector<std::int64_t> days = weekdays_from(monday(), 10);
    const std::vector<Bar> chart = nyse_daily_chart(days);
    const NativeInstrumentFeed feed = us10y_like_daily_feed(days);
    NativeRunSpec spec = nyse_spec("twin-late", "D");
    spec.instrument_feeds.push_back(feed);
    spec.subscriptions.push_back(instrument_series(feed));
    InstrumentHost kernel;
    if (!run_batch(kernel, spec, chart)) return;

    ForeignShape pine;
    prime_chart(pine, spec);
    // Registered under Pine's bare "D"; installed under the manifest's "1D".
    pine.sites = {{0, "SYN:US10Y", "D", false, false, false}};
    NativeInstrumentFeed as_manifest = feed;
    as_manifest.tf = "1D";
    CHECK(install(pine, as_manifest));
    if (!run_pine(pine, spec, chart)) return;
    // Measured: a requested series begins with its first bar that opens at or
    // behind midnight UTC of the run's first date. Row zero opens an hour
    // before it.
    check_rows(pine, 0, kernel, 0, feed, true, 1);
    CHECK(!pine.rows.empty() && std::isnan(pine.rows[0].at(0).close));
}

// ---- 3. the weekend under gaps off and on ---------------------------------

void twin_weekend() {
    scenario = "twin: 24x7 daily chart <- weekday-only daily feed, gaps off and on";
    const std::vector<Bar> chart = continuous_daily_chart(monday(), 14);
    const NativeInstrumentFeed feed = weekday_daily_feed(weekdays_from(monday(), 10));
    NativeRunSpec spec = continuous_spec("twin-weekend", "D");
    spec.instrument_feeds.push_back(feed);
    spec.subscriptions.push_back(instrument_series(feed, false, false));
    spec.subscriptions.push_back(instrument_series(feed, false, true));
    InstrumentHost kernel(2);
    if (!run_batch(kernel, spec, chart)) return;

    ForeignShape pine;
    prime_chart(pine, spec);
    pine.sites = {{0, "SYN:DXY", "D", false, false, false}, {1, "SYN:DXY", "D", false, true, false}};
    CHECK(install(pine, feed));
    if (!run_pine(pine, spec, chart)) return;
    // Measured: a requested series begins with its first bar that opens at or
    // behind midnight UTC of the run's first date. Row zero opens two hours
    // before it, so neither gap policy shows it.
    check_rows(pine, 0, kernel, 0, feed, true, 1);
    // gaps_on: the value only (codegen's clear_security clears the site's
    // history with it, so its [1] reads are the generated code's, not a
    // kernel fact).
    check_rows(pine, 1, kernel, 1, feed, false, 1);
}

// ---- 4. a finer foreign feed under a daily chart, lookahead and [1] -------

void twin_lookahead_offset() {
    scenario = "twin: US_EQ_A-1D-like chart <- VIX-240-like feed, lookahead on, [1]";
    const std::vector<std::int64_t> days = weekdays_from(monday(), 8);
    const std::vector<Bar> chart = nyse_daily_chart(days);
    const NativeInstrumentFeed feed = vix_like_240_feed(days);
    NativeRunSpec spec = nyse_spec("twin-lookahead", "D");
    spec.instrument_feeds.push_back(feed);
    spec.subscriptions.push_back(instrument_series(feed, true, false));
    InstrumentHost kernel;
    if (!run_batch(kernel, spec, chart)) return;

    ForeignShape pine;
    prime_chart(pine, spec);
    pine.sites = {{0, "SYN:VIX", "240", true, false, false}};
    CHECK(install(pine, feed));
    if (!run_pine(pine, spec, chart)) return;
    check_rows(pine, 0, kernel, 0, feed, true);
    // The report's pin through the adapter: [time[1], time_close[1], close[1],
    // bar_index] on the first chart bar is [11:15Z, 13:26Z, bar 1's close, 2].
    if (!pine.rows.empty()) {
        const Row& first = pine.rows[0].at(0);
        CHECK(first.bar_index == 2.0);
        CHECK(first.time1 == static_cast<double>(monday() + 11 * kHour + 15 * kMinute));
        CHECK(first.time_close1 == static_cast<double>(monday() + 13 * kHour + 26 * kMinute));
        CHECK(same(first.close1, feed.bars[1].close));
    }
}

// ---- 5. beside a same-symbol site, on either drive -------------------------

void twin_beside_same_symbol() {
    scenario = "twin: a foreign site beside a same-symbol site";
    const std::vector<std::int64_t> days = {monday()};
    const std::vector<Bar> chart = nyse_quarter_chart(days);
    const NativeInstrumentFeed feed = dxy_like_quarter_feed(monday(), monday() + kDay);
    NativeRunSpec spec = nyse_spec("twin-beside", "15");
    spec.instrument_feeds.push_back(feed);
    spec.subscriptions.push_back(instrument_series(feed));
    InstrumentHost kernel;
    if (!run_batch(kernel, spec, chart)) return;

    // The same-symbol "60" site alone: the reference for its values.
    ForeignShape alone;
    prime_chart(alone, spec);
    alone.sites = {{0, "", "60", false, false, false}};
    if (!run_pine(alone, spec, chart)) return;

    // Same-symbol first (sec_id 0, dense): the kernel steps that one.
    {
        ForeignShape pine;
        prime_chart(pine, spec);
        pine.sites = {{0, "", "60", false, false, false}, {1, "SYN:DXY", "15", false, false, false}};
        CHECK(install(pine, feed));
        if (!run_pine(pine, spec, chart)) return;
        check_rows(pine, 1, kernel, 0, feed, true);
        CHECK(pine.rows.size() == alone.rows.size());
        for (std::size_t j = 0; j < pine.rows.size() && j < alone.rows.size(); ++j) {
            CHECK(same_value(pine.rows[j].at(0).close, alone.rows[j].at(0).close));
            CHECK(same_value(pine.rows[j].at(0).time, alone.rows[j].at(0).time));
        }
        const auto view = pine.native_state();
        CHECK(view.spec != nullptr && view.spec->subscriptions.size() == 1
              && view.spec->subscriptions[0].source == NativeSeriesSource::Input);
    }
    // Foreign first (sec_id 0): the same-symbol site is not dense from 0, so it
    // stays on the adapter's own drive too.
    {
        ForeignShape pine;
        prime_chart(pine, spec);
        pine.sites = {{0, "SYN:DXY", "15", false, false, false}, {1, "", "60", false, false, false}};
        CHECK(install(pine, feed));
        if (!run_pine(pine, spec, chart)) return;
        check_rows(pine, 0, kernel, 0, feed, true);
        for (std::size_t j = 0; j < pine.rows.size() && j < alone.rows.size(); ++j) {
            CHECK(same_value(pine.rows[j].at(1).close, alone.rows[j].at(0).close));
        }
        const auto view = pine.native_state();
        CHECK(view.spec != nullptr && view.spec->subscriptions.empty());
    }
}

// ---- 6. ignore_invalid_symbol and the fail-closed refusals -----------------

void twin_invalid_and_refusals() {
    scenario = "twin: invalid symbols and fail-closed refusals";
    const std::vector<std::int64_t> days = weekdays_from(monday(), 3);
    const std::vector<Bar> chart = nyse_daily_chart(days);
    const NativeInstrumentFeed feed = us10y_like_daily_feed(days);
    const NativeRunSpec spec = nyse_spec("twin-refusals", "D");
    {
        // An invalid symbol under ignore_invalid_symbol reads na throughout.
        ForeignShape pine;
        prime_chart(pine, spec);
        pine.sites = {{0, "SYN:GONE", "D", false, false, true}};
        CHECK(pine.set_symbol_facts("SYN:GONE", "valid", "false"));
        if (run_pine(pine, spec, chart)) {
            CHECK(pine.rows.size() == chart.size());
            for (const auto& row : pine.rows) CHECK(std::isnan(row.at(0).close));
        }
    }
    {
        // Without it, the run fails closed naming the symbol.
        ForeignShape pine;
        prime_chart(pine, spec);
        pine.sites = {{0, "SYN:GONE", "D", false, false, false}};
        CHECK(pine.set_symbol_facts("SYN:GONE", "valid", "false"));
        pine.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
                 MagnifierDistribution::ENDPOINTS);
        CHECK(pine.last_error() == "request.security: symbol 'SYN:GONE' is invalid");
        CHECK(pine.rows.empty());
    }
    {
        // A registered key with no installed feed fails closed, naming the key
        // and the timeframe -- ignore_invalid_symbol does not excuse missing data.
        ForeignShape pine;
        prime_chart(pine, spec);
        pine.sites = {{0, "SYN:US10Y", "60", false, false, true}};
        CHECK(install(pine, feed));
        pine.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
                 MagnifierDistribution::ENDPOINTS);
        CHECK(pine.last_error()
              == "request.security: no feed is installed for symbol 'SYN:US10Y' at timeframe '60'");
    }
    {
        // Streams refuse an installed symbol feed at stream_begin.
        ForeignShape pine;
        prime_chart(pine, spec);
        CHECK(install(pine, feed));
        CHECK(!pine.stream_begin(chart.data(), static_cast<int>(chart.size()), "D", "D"));
        CHECK(pine.last_error()
              == "request.security symbol feeds and recorded request series support historical "
                 "runs only");
    }
    {
        // The doors refuse malformed input by name and install nothing.
        ForeignShape pine;
        NativeInstrumentFeed bad = feed;
        bad.close_ms[1] = bad.bars[1].timestamp;
        CHECK(!pine.set_symbol_feed(bad.instrument, bad.tf, bad.bars.data(), bad.close_ms.data(),
                                    static_cast<int>(bad.bars.size())));
        CHECK(pine.last_error().find("strategy_set_symbol_feed: feed refused") == 0);
        CHECK(!pine.set_symbol_feed("SYN:X", "7Q", feed.bars.data(), feed.close_ms.data(), 1));
        CHECK(!pine.set_symbol_feed_column("SYN:NOPE", "D", "x", nullptr, 0));
        CHECK(!pine.set_symbol_facts("SYN:X", "mintick", "-1"));
        CHECK(!pine.set_symbol_facts("SYN:X", "valid", "maybe"));
        // expectation corrected: the field "color" -> a field without a name,
        // because every named field of a symbol's record is kept for the script.
        CHECK(!pine.set_symbol_facts("SYN:X", "", "red"));
        CHECK(install(pine, feed));
        std::vector<double> short_column(feed.bars.size() - 1, 1.0);
        CHECK(!pine.set_symbol_feed_column(feed.instrument, feed.tf, "x", short_column.data(),
                                           static_cast<int>(short_column.size())));
    }
}

// ---- 7. the broker hash ----------------------------------------------------

void twin_hash() {
    scenario = "twin: broker hash";
    const std::vector<std::int64_t> days = weekdays_from(monday(), 5);
    const std::vector<Bar> chart = nyse_daily_chart(days);
    const NativeInstrumentFeed feed = us10y_like_daily_feed(days);
    const NativeRunSpec spec = nyse_spec("twin-hash", "D");
    const auto run_hash = [&](const NativeInstrumentFeed& installed, bool with_site)
            -> std::optional<std::uint64_t> {
        ForeignShape pine;
        prime_chart(pine, spec);
        if (with_site) pine.sites = {{0, "SYN:US10Y", "D", false, false, false}};
        if (with_site) {
            const bool ready = install(pine, installed);
            CHECK(ready);
            if (!ready) {
                std::printf("NOT COMPARED [%s]: expected installed feed, got %s\n",
                            scenario, pine.last_error().c_str());
                return std::nullopt;
            }
        }
        if (!run_pine(pine, spec, chart)) return std::nullopt;
        return pine.broker_state_hash();
    };
    const auto plain = run_hash(NativeInstrumentFeed{}, false);
    if (!plain) return;
    const auto with_feed = run_hash(feed, true);
    if (!with_feed) return;
    const auto replay = run_hash(feed, true);
    if (!replay) return;
    CHECK(*replay == *with_feed);
    CHECK(*with_feed != *plain);
    NativeInstrumentFeed other = feed;
    other.close_ms[2] -= kMinute;
    const auto changed = run_hash(other, true);
    if (changed) CHECK(*changed != *with_feed);
}

// ---- 8. a chart of months that is its own input ----------------------------

void twin_monthly() {
    scenario = "twin: monthly chart <- monthly feed";
    std::vector<Bar> chart;
    FeedBuilder other("SYN:OTHER", "M", 100.0);
    for (int month = 1; month <= 4; ++month) {
        const std::int64_t open = utc_ms(2025, month, 1);
        chart.push_back(make_bar(open, month, 80000.0, 9.0));
        other.add(open, utc_ms(2025, month + 1, 1));
    }
    NativeRunSpec spec = continuous_spec("twin-monthly", "M");
    spec.instrument_feeds.push_back(other.feed);
    spec.subscriptions.push_back(instrument_series(other.feed));
    InstrumentHost kernel;
    if (!run_batch(kernel, spec, chart)) return;

    for (const char* input : {"M", "1M"}) {
        spec.input_tf = input;
        ForeignShape pine;
        prime_chart(pine, spec);
        pine.sites = {{0, "SYN:OTHER", "M", false, false, false}};
        CHECK(install(pine, other.feed));
        if (!run_pine(pine, spec, chart)) return;
        check_rows(pine, 0, kernel, 0, other.feed, true);
        // docker/README.md: "with `lookahead` off a chart bar reads the latest
        // requested bar whose close is at or before the chart bar's close".
        for (std::size_t j = 0; j < pine.rows.size(); ++j)
            CHECK(pine.rows[j].at(0).close == other.feed.bars[j].close);
    }
}

// ---- 9. a chart cut from finer bars ----------------------------------------

void twin_cut_chart() {
    scenario = "twin: hours cut from quarters <- DXY-like 23h feed";
    const std::vector<Bar> quarters = nyse_quarter_chart({monday()});
    const NativeRunSpec spec = nyse_spec("twin-cut", "15");
    ForeignShape pine;
    prime_chart(pine, spec);
    pine.sites = {{0, "SYN:DXY", "15", false, false, false}, {1, "SYN:DXY", "15", true, false, false}};
    CHECK(install(pine, dxy_like_quarter_feed(monday(), monday() + kDay)));
    pine.run(quarters.data(), static_cast<int>(quarters.size()), "15", "60", false, 4,
             MagnifierDistribution::ENDPOINTS);
    CHECK(pine.last_error().empty());
    // docker/README.md, the merge rule: without lookahead the latest quarter
    // closed by the chart bar's close, with it the latest opened by its open.
    // Quarter 0 of the feed opens at 00:00Z. The hours open at 13:30Z (quarter
    // 54), 14:30Z (58) and so on; the last one ends with the session, at 20:00Z.
    const double closed[] = {57.0, 61.0, 65.0, 69.0, 73.0, 77.0, 79.0};
    const double opened[] = {54.0, 58.0, 62.0, 66.0, 70.0, 74.0, 78.0};
    CHECK(pine.rows.size() == 7);
    for (std::size_t j = 0; j < pine.rows.size() && j < 7; ++j) {
        CHECK(pine.rows[j].at(0).bar_index == closed[j]);
        CHECK(pine.rows[j].at(1).bar_index == opened[j]);
    }
}

// ---- 10. the first bars of the other symbol's file --------------------------

// The close that every chart bar reads; `stated` names another first day for
// the requests than the chart's (security_range_start_ms).
std::vector<double> closes_read(const NativeRunSpec& spec, const std::vector<Bar>& chart,
                                const NativeInstrumentFeed& feed, bool lookahead,
                                std::optional<std::int64_t> stated = std::nullopt) {
    ForeignShape pine;
    prime_chart(pine, spec);
    if (stated)
        pine.set_syminfo_metadata("security_range_start_ms", static_cast<double>(*stated));
    pine.sites = {{0, feed.instrument, feed.tf, lookahead, false, false}};
    CHECK(install(pine, feed));
    std::vector<double> closes;
    if (!run_pine(pine, spec, chart)) return closes;
    for (const auto& row : pine.rows) closes.push_back(row.at(0).close);
    return closes;
}

void check_closes(const char* name, const std::vector<double>& got,
                  const std::vector<double>& want) {
    scenario = name;
    CHECK(got.size() == want.size());
    for (std::size_t j = 0; j < got.size() && j < want.size(); ++j) {
        if (!same_value(got[j], want[j]))
            std::printf("  chart bar %zu: got %.6g, want %.6g\n", j, got[j], want[j]);
        CHECK(same_value(got[j], want[j]));
    }
}

void twin_first_bars() {
    const double none = na<double>();
    const std::int64_t wednesday = monday() + 2 * kDay;
    const NativeRunSpec daily = continuous_spec("twin-first", "D");
    {
        // The file begins on a Wednesday inside the chart. That part of a week
        // shows when the week closes, on Friday's bar.
        scenario = "twin: a week that the file begins in";
        FeedBuilder weeks("SYN:OTHER", "W", 50.0);
        weeks.add(wednesday, monday() + 5 * kDay);
        weeks.add(monday() + 7 * kDay, monday() + 12 * kDay);
        std::vector<double> want(4, none);
        want.insert(want.end(), 7, weeks.feed.bars[0].close);
        want.insert(want.end(), 3, weeks.feed.bars[1].close);
        check_closes("twin: a week that the file begins in",
                     closes_read(daily, continuous_daily_chart(monday(), 14), weeks.feed, false),
                     want);
    }
    {
        // The chart begins on a Wednesday, the file two Mondays before.
        FeedBuilder weeks("SYN:OTHER", "W", 50.0);
        for (int week = -1; week <= 1; ++week)
            weeks.add(monday() + week * 7 * kDay, monday() + (week * 7 + 5) * kDay);
        const std::vector<Bar> chart = continuous_daily_chart(wednesday, 12);
        // The requests begin with the chart: the running week began before it,
        // so the first one that shows is the next, on its Friday.
        scenario = "twin: weeks from before the chart";
        std::vector<double> want(9, none);
        want.insert(want.end(), 3, weeks.feed.bars[2].close);
        check_closes("twin: weeks from before the chart",
                     closes_read(daily, chart, weeks.feed, false), want);
        // With the file's first day named, the week before is there from the
        // chart's first bar on, and the running one is whole on its Friday.
        scenario = "twin: weeks from before the chart, their first day named";
        want.assign(2, weeks.feed.bars[0].close);
        want.insert(want.end(), 7, weeks.feed.bars[1].close);
        want.insert(want.end(), 3, weeks.feed.bars[2].close);
        check_closes("twin: weeks from before the chart, their first day named",
                     closes_read(daily, chart, weeks.feed, false, monday() - 7 * kDay), want);
    }
    {
        // Two hours of quarters from midnight on. The other symbol's day has
        // been open since 22:00Z the evening before.
        scenario = "twin: the day before a chart of quarters";
        const NativeInstrumentFeed days = weekday_daily_feed(weekdays_from(monday(), 4));
        const NativeRunSpec quarters = continuous_spec("twin-first", "15");
        const std::vector<Bar> chart = continuous_quarter_chart(wednesday, 8);
        for (const bool lookahead : {false, true}) {
            check_closes("twin: the day before a chart of quarters",
                         closes_read(quarters, chart, days, lookahead),
                         std::vector<double>(chart.size(), none));
            // Asked from ten days before the chart's first bar: the day before,
            // whole, or with lookahead the running one.
            check_closes("twin: the day before a chart of quarters, ten days asked for",
                         closes_read(quarters, chart, days, lookahead, wednesday - 10 * kDay),
                         std::vector<double>(chart.size(), days.bars[lookahead ? 2 : 1].close));
        }
    }
}

// A real run must reach the chosen refusal. A setup check, a different Pine
// error, missing rows after a successful run, or a crash cannot prove it.
int failed_run_child(bool wrong_cause) {
    scenario = "injected run";
    const auto days = weekdays_from(monday(), 3);
    const auto chart = nyse_daily_chart(days);
    const auto feed = us10y_like_daily_feed(days);
    const auto spec = nyse_spec("twin-control", "D");
    ForeignShape pine;
    prime_chart(pine, spec);
    pine.sites = {{0, "SYN:US10Y", "60", false, false, false}};
    CHECK(install(pine, feed));  // D exists; 60 does not.
    if (wrong_cause) CHECK(pine.set_symbol_facts("SYN:US10Y", "valid", "false"));
    if (failures != 0) return 2;

    const int before = failures;
    const bool ran = run_pine(pine, spec, chart);
    std::printf("child: run=%s failures=%d error=%s\n", ran ? "completed" : "refused",
                failures - before, pine.last_error().c_str());
    return failures == 0 ? 0 : 1; // The same failure counter that decides the normal twin.
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--crash-control") {
        std::fputs("twin crash control: aborting\n", stderr);
        std::fflush(stderr);
        std::abort();
    }
    if (argc == 2 && std::string(argv[1]) == "--missing-feed") return failed_run_child(false);
    if (argc == 2 && std::string(argv[1]) == "--invalid-symbol") return failed_run_child(true);
    if (argc != 1) return 2;
    twin_foreign_session();
    twin_daily_late();
    twin_weekend();
    twin_lookahead_offset();
    twin_beside_same_symbol();
    twin_invalid_and_refusals();
    twin_hash();
    twin_monthly();
    twin_cut_chart();
    twin_first_bars();
    std::printf("test_native_instrument_feed_twin: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
