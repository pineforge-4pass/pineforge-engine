#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
constexpr std::int64_t minute = 60000;
constexpr int quarter = 15;
constexpr char legs[] = "1500-0420,0845-1415";
int failures = 0;

#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

bool count(const char* name, std::size_t actual, std::size_t expected) {
    if (actual == expected) return true;
    ++failures;
    std::fprintf(stderr, "NOT COMPARED %s: expected %zu, got %zu\n", name, expected, actual);
    return false;
}

std::vector<Bar> feed(int open, int span, int step = 1) {
    std::vector<Bar> bars;
    for (int t = 0; t < span; t += step) {
        const double o = 400 + 5 * t;
        bars.push_back({o, o + 4, o - 2, o + 1, 3, (open + t) * minute});
    }
    return bars;
}

void clock_row(const char* name, const char* session, const char* chart, const char* source,
               const char* expected, const char* actual, const char* lower,
               int open, int span, int step, bool magnified = true, const char* zone = "UTC") {
    const auto bars = feed(open, span, step);
    const auto rows = history_tick_window(bars.data(), static_cast<int>(bars.size()),
                                          source, chart, session, zone, magnified);
    if (!count(name, rows.size(), 1)) return;
    const auto& row = rows.front();
    if (!row.reason.empty() || row.required_input_clock != expected
        || row.actual_input_clock != actual || row.lower_clock != lower) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: expected clocks %s/%s/%s and admitted; got %s/%s/%s (%s)\n",
                     name, expected, actual, lower, row.required_input_clock.c_str(),
                     row.actual_input_clock.c_str(), row.lower_clock.c_str(), row.reason.c_str());
    }
}

void clocks() {
    // Measured (N1, H1223): minute input on the two-leg chart.
    clock_row("measured (N1) session", legs, "15", "1", "1m", "1m", "2m", 15 * 60, 15, 1);
    clock_row("derived continuous", "24x7", "15", "1", "1m", "1m", "2m", 0, 15, 1);
    // The unsupplied second leg sets the clock even on the aligned first leg.
    clock_row("derived leg offset", legs, "60", "5", "5m", "5m", "10m", 15 * 60, 60, 5);
    // The leg opens on a local whole hour but a half-hour off the UTC hour.
    clock_row("derived epoch offset", "0800-1200", "1D", "30", "30m", "30m", "60m",
              6 * 60 + 30, 4 * 60, 30, true, "UTC+1:30");
    clock_row("derived control", "24x7", "30", "5", "5m", "5m", "5m", 0, 30, 5);
    clock_row("derived control", "24x7", "60", "10", "10m", "10m", "10m", 0, 60, 10);
    clock_row("derived control", "24x7", "1D", "60", "60m", "60m", "60m", 0, 24 * 60, 60);
    clock_row("derived control off", legs, "15", "15", "15m", "15m", "none", 15 * 60, 15, 15, false);
}

struct Reader : PineStrategyHost {
    struct Read { int chart; Bar bar; std::size_t lots; };
    struct Fill { std::string id; double price; std::int64_t chart; };
    std::vector<Read> reads;
    std::vector<Fill> fills;

    explicit Reader(const char* session) {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        config.initial_capital = 1000000;
        config.pyramiding = 256;
        configure_pine_strategy(config);
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() >= 4) return; // The following bar supplies the last fill.
        reads.push_back({pine_bar_index(), bar, physical_position().lot_count});
        strategy_entry(std::to_string(reads.size()), true, na<double>(), na<double>(), 1);
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.resolved_price, fill.interval_open_ms()});
    }
};

struct Point { double quote; bool waits_for_next; };

void pair(std::vector<Point>& points, const Bar& first, const Bar& last) {
    const double high = std::max(first.high, last.high), low = std::min(first.low, last.low);
    const bool high_first = high - first.open < first.open - low;
    points.insert(points.end(), {{first.open, false}, {high_first ? high : low, false},
                                 {high_first ? low : high, false}, {last.close, true}});
}

// Measured (N1): the first four chart bars after either leg opens.
void session_walk(int open) {
    auto bars = feed(open, 5 * quarter);
    // Put distinct, unvisited extremes on the two minutes lent to the next bars.
    bars[14] = {859, 967, 138, 831, 3, bars[14].timestamp};
    bars[44] = {376, 997, 184, 387, 3, bars[44].timestamp};
    Reader reader(legs);
    reader.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
    if (!reader.last_error().empty()) {
        ++failures;
        std::fprintf(stderr, "NOT COMPARED measured (N1) walk: expected completed run, got %s\n",
                     reader.last_error().c_str());
        return;
    }
    const auto& rows = reader.history_tick_coverage();
    // expectation corrected: 122 -> 124, because every tick includes
    // both ends of the two closing jumps (rule 24).
    if (!count("measured (N1) chart rows", rows.size(), 5)
        || !count("history bodies", reader.reads.size(), 2 * (29 + 33))) return;
    const bool compare_fills = count("measured (N1) fills", reader.fills.size(), reader.reads.size());
    std::size_t index = 0;
    for (int chart = 0; chart < 4; ++chart) {
        const int begin = chart * quarter, end = begin + quarter;
        std::vector<Point> points;
        // expectation corrected: 4 -> 1, because a distinct chart open has one
        // halt and no second round (rules 1 and 24).
        if (chart % 2) points.push_back({bars[begin].open, true});
        for (int i = begin - chart % 2; i + 1 < end; i += 2)
            pair(points, bars[i], bars[i + 1]);
        if (points.back().quote != bars[end - 1].close)
            points.push_back({bars[end - 1].close, true});
        const auto& row = rows[chart];
        CHECK(row.reason.empty() && row.required_input_clock == "1m");
        CHECK(row.required_points == static_cast<int>(points.size()));
        CHECK(row.actual_points == row.required_points && row.bodies == static_cast<int>(points.size()));
        double high = bars[begin].open, low = high;
        for (std::size_t k = 0; k < points.size(); ++k, ++index) {
            const auto& read = reader.reads[index];
            const auto& p = points[k];
            const bool terminal = k + 1 == points.size();
            CHECK(read.chart == chart && read.bar.close == p.quote);
            high = std::max(high, p.quote);
            low = std::min(low, p.quote);
            if (terminal) {
                high = bars[begin].high;
                low = bars[begin].low;
                for (int i = begin + 1; i < end; ++i) {
                    high = std::max(high, bars[i].high);
                    low = std::min(low, bars[i].low);
                }
            }
            // expectation corrected: 7 -> 4, because the chart open precedes just
            // the straddler's open and two extremes here (rules 1 and 24).
            if (terminal || chart % 2 == 0 || k < 4)
                CHECK(read.bar.high == high && read.bar.low == low);
            CHECK(read.lots == index);
            if (!compare_fills) continue;
            const auto& fill = reader.fills[index];
            // expectation corrected: chart open -> first smaller open, because the
            // order waits for that halt (rules 1 and 24).
            const double price = terminal ? bars[end].open
                : p.waits_for_next ? points[k + 1].quote : p.quote;
            if (fill.price != price || fill.id != std::to_string(index + 1)
                || fill.chart != bars[terminal ? end : begin].timestamp) {
                ++failures;
                std::fprintf(stderr, "FAIL measured (N1) fill: chart %d execution %zu, expected %.0f, got %.0f (%s)\n",
                             chart, k + 1, price, fill.price, fill.id.c_str());
            }
        }
    }
}

void unmeasured_edges() {
    // Gap read-off, lines 19–21: the later minute alone forms the crossing.
    const auto continuous = feed(quarter, 2 * quarter);
    auto rows = history_tick_window(continuous.data(), static_cast<int>(continuous.size()),
                                    "1", "15", "24x7", "UTC", true);
    if (count("derived continuous phases", rows.size(), 2)) {
        CHECK(rows[0].phase == "starts with straddler");
        CHECK(rows[0].reason.empty() && !rows[0].missing_from_ms && !rows[0].missing_to_ms);
        CHECK(rows[0].available_from_ms == quarter * minute);
        CHECK(rows[0].required_slots == 8 && rows[0].actual_slots == 8);
        CHECK(rows[0].required_points == 32 && rows[0].actual_points == 32);
        // "on the way; a jump, if the last smaller bar closes elsewhere"
        CHECK(rows[1].reason.empty() && rows[1].actual_points == 29);
    }
    // Derived: the last bar of an odd-length leg owns its clipped last group.
    constexpr char session[] = "0023-0108";
    auto bars = feed(23, 3 * quarter);
    rows = history_tick_window(bars.data(), static_cast<int>(bars.size()), "1", "15", session, "UTC", true);
    if (count("derived odd leg", rows.size(), 3)) {
        CHECK(rows.back().reason.empty() && rows.back().actual_slots == 8 && rows.back().actual_points == 32);
        const auto path = tradingview_magnifier_bars(bars.data(), static_cast<int>(bars.size()),
                                                     "1", "15", session, "UTC");
        // Recorded on TradingView (2026-12-15): a smaller bar belongs to the chart bar in which it ends.
        if (count("derived clipped path", path.size(), 7 + 8 + 8)) {
            const auto& last = path.back();
            CHECK(last.timestamp == bars.back().timestamp && last.volume == bars.back().volume);
            CHECK(last.open == bars.back().open && last.close == bars.back().close);
        }
    }
    // Gap read-off, lines 5 and 19–21: the first chart ends at its last
    // trade. The next chart owns the crossing and uses only its own minute.
    const auto missing = bars[quarter - 1].timestamp;
    bars.erase(bars.begin() + quarter - 1);
    rows = history_tick_window(bars.data(), static_cast<int>(bars.size()), "1", "15", session, "UTC", true);
    if (count("derived missing minute", rows.size(), 3)) {
        for (int i : {0, 1}) {
            CHECK(rows[i].reason.empty() && !rows[i].missing_from_ms && !rows[i].missing_to_ms);
            CHECK(rows[i].required_slots == 7 + i && rows[i].actual_slots == 7 + i);
            CHECK(rows[i].required_points == 4 * (7 + i) && rows[i].actual_points == rows[i].required_points);
        }
        CHECK(rows[0].available_to_ms == missing);
        CHECK(rows[1].available_from_ms == missing + minute);
        CHECK(rows.back().reason.empty());
    }
}

struct Chart : PineStrategyHost {
    std::vector<Bar> chart;
    std::vector<std::int64_t> children;
    bool buy;
    double entry, limit, stop;

    Chart(bool buy, double entry, double limit, double stop)
        : buy(buy), entry(entry), limit(limit), stop(stop) {
        PineStrategyConfig config{};
        config.initial_capital = 1000000;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar& bar) override {
        chart.push_back(bar);
        if (chart.size() != 1) return;
        strategy_entry("in", buy, na<double>(), entry, 1);
        strategy_exit("out", "in", limit, stop);
    }

    void on_native_sub_bar(const Bar& bar, const NativeDecisionContext&) override {
        children.push_back(bar.timestamp);
    }

    void set_chart(const std::vector<Bar>& bars) {
        CHECK(set_chart_bars(bars.data(), static_cast<int>(bars.size())));
    }

    void check(const std::vector<Bar>& bars, const std::vector<Bar>& minutes,
               const std::vector<std::int64_t>& slots, int fill, int exit, int best, int worst,
               const char* chart_tf = "1D", const char* feed_tf = "D") {
        // A request has different values at the first stamp and no later
        // stamps. Neither fact changes the recorded chart.
        const Bar requested{99, 120, 90, 115, 100, bars.front().timestamp};
        CHECK(set_native_security_feed(feed_tf, &requested, 1));
        set_chart(bars);
        run(minutes.data(), static_cast<int>(minutes.size()), "1", chart_tf, true);
        if (!last_error().empty() || last_run_status() != 0) {
            ++failures;
            std::fprintf(stderr, "NOT COMPARED chart walk: expected success, got %d %s\n",
                         last_run_status(), last_error().c_str());
            return;
        }
        if (!count("smaller bars", children.size(), slots.size())) return;
        CHECK(children == slots);
        if (!count("chart callbacks", chart.size(), bars.size())) return;
        for (std::size_t i = 0; i < chart.size(); ++i) {
            const auto& got = chart[i];
            const auto& want = bars[i];
            CHECK(got.timestamp == want.timestamp && got.open == want.open && got.high == want.high
                  && got.low == want.low && got.close == want.close && got.volume == want.volume);
        }
        if (!count("closed trade", trade_count(), 1)) return;
        const auto& trade = get_trade(0);
        CHECK(trade.entry_time == bars[1].timestamp && trade.exit_time == bars.back().timestamp);
        // One share, no costs. Compare the actual moves between the quoted ticks.
        CHECK(trade.entry_price == fill * 0.01 && trade.exit_price == exit * 0.01);
        CHECK(trade.max_runup == std::abs(best * 0.01 - fill * 0.01));
        CHECK(trade.max_drawdown == std::abs(worst * 0.01 - fill * 0.01));
    }
};

void daily_walk() {
    constexpr auto day = 1440 * minute;
    constexpr auto hour = 60 * minute;
    const Bar send{120, 124, 119, 123, 30, day};

    // The low comes first in the minutes, but the high is nearer the
    // hourly open. The buy fills on the way up and stops on the way down.
    Chart(true, 128, 135, 119).check(
        {send, {125, 140, 108, 127, 40, 2 * day}},
        {send, {126, 127, 116, 126, 1, 2 * day},
         {126, 130, 125, 129, 2, 2 * day + 12 * minute},
         {129, 138, 124, 128, 3, 2 * day + hour}},
        {day, 2 * day, 2 * day + hour}, 12800, 11900, 13000, 11900);

    // The short reaches its limit in the second hour. A higher price
    // in the third hour cannot increase the closed trade's drawdown.
    Chart(false, 120, 114, 130).check(
        {send, {124, 133, 110, 115, 36, 2 * day}},
        {send, {124, 125, 118, 122, 4, 2 * day},
         {122, 125, 111, 113, 3, 2 * day + hour},
         {113, 132, 112, 116, 5, 2 * day + 2 * hour}},
        {day, 2 * day, 2 * day + hour, 2 * day + 2 * hour}, 12000, 11400, 11400, 12500);

    // The chart low reaches the limit but the smaller bars do not.
    // The next chart open crosses the stop before the first smaller open.
    Chart(false, 120, 115, 130).check(
        {send, {124, 126, 115, 119, 6, 2 * day}, {132, 140, 129, 134, 8, 3 * day}},
        {send, {124, 125, 116, 119, 2, 2 * day}, {135, 139, 131, 134, 4, 3 * day}},
        {day, 2 * day, 3 * day}, 12000, 13200, 11600, 13200);

    // A separate opening print takes the stop. The closing jump takes
    // the limit, even though the smaller bar never reaches that price.
    Chart(true, 125, 131, 110).check(
        {send, {126, 133, 120, 132, 20, 2 * day}},
        {send, {124, 130, 121, 129, 8, 2 * day}}, {day, 2 * day}, 12600, 13200, 13200, 12100);

    // A sell stop crossed by the jump to the first smaller open takes
    // that opening price. The attached buy stop is already marketable.
    Chart(false, 120, na<double>(), 118).check(
        {send, {122, 127, 112, 123, 9, 2 * day}},
        {send, {119, 126, 113, 122, 3, 2 * day}},
        {day, 2 * day}, 11900, 11900, 11900, 11900);
}

void chart_prints_around_smaller_bars() {
    // An hour owns ten-minute bars. The first two minutes of the second
    // hour supply one bar. Neither its open nor its close is the chart's.
    const Bar first{120, 124, 119, 123, 30, 0};
    Chart(true, 125, 131, 110).check(
        {first, {126, 133, 120, 132, 20, 60 * minute}},
        {first, {124, 125, 121, 124, 2, 60 * minute}, {124, 130, 123, 129, 6, 61 * minute},
         {129, 130, 127, 129, 2, 119 * minute}},
        {0, 60 * minute, 119 * minute}, 12600, 13200, 13200, 12100, "60", "60");
}

void hours_after_an_early_close() {
    // The first day ends halfway through the second hour. On the next
    // day the stop entry is reached in the fourth hour, after a gap.
    constexpr auto day = 1440 * minute;
    const Bar send{50, 52, 49, 50, 90, day};
    const Bar chart{50, 61, 48, 55, 240, 2 * day};
    std::vector<Bar> prices;
    for (int i = 0; i < 90; ++i)
        prices.push_back({50, 52, 49, 50, 1, day + i * minute});
    for (int i = 0; i < 240; ++i) {
        if (i >= 60 && i < 70) continue;
        const auto stamp = 2 * day + i * minute;
        if (i < 180) prices.push_back({50, 53, 49, 50, 1, stamp});
        else prices.push_back({56, 59, 50, 52, 1, stamp});
    }
    std::vector<std::int64_t> slots{day, day + 60 * minute};
    for (int i : {0, 70, 120, 180}) slots.push_back(2 * day + i * minute);
    Chart(true, 57, 62, 54).check(
        {send, chart}, prices, slots, 5700, 5400, 5900, 5400);
}

void chart_mark_with_a_sparse_request() {
    constexpr auto day = 1440 * minute;
    // Both chart bars are dated before the session. A request
    // covers only the first and has different prices.
    constexpr auto label = day + 17 * 60 * minute;
    constexpr auto open = label + 60 * minute;
    const Bar request{110, 120, 109, 114, 20, label};
    const Bar minutes[] = {{120, 123, 117, 121, 2, open}, {124, 130, 121, 129, 8, open + day}};
    Chart host(true, 125, 140, 110);
    // The session names all seven days: the dates here fall on a Friday and
    // a Saturday, and this test is about the walk, not the weekend.
    host.set_syminfo_session("1800-1700:1234567");
    CHECK(host.set_native_security_feed("D", &request, 1));
    host.set_chart({{120, 124, 119, 123, 30, label}, {126, 133, 120, 132, 20, label + day}});
    host.run(minutes, 2, "1", "1D", true);
    CHECK(host.last_error().empty());
    if (!count("chart bars with a separate request", host.chart.size(), 2)
        || !count("open lot at the end", host.report_trade_count(), 1)) return;
    CHECK(host.chart[0].high == 124 && host.chart[0].close == 123 && host.chart[0].volume == 30);
    const auto& row = host.get_report_trade(0);
    CHECK(row.open_at_end && row.entry_price == 126 && row.exit_price == 132);
    CHECK(host.chart[1].timestamp == label + day && host.chart[1].close == 132);
    CHECK(row.entry_time == label + day && row.exit_time == label + day && row.pnl == 6);
}

struct Requests : Chart {
    struct Read { std::size_t chart; int site; Bar bar; bool complete; };
    // What the script reads by itself: the first timeframe, requested while it runs
    // as a value and as an array, and when the next chart bar opens.
    struct Own { double value; std::vector<double> rows; std::int64_t next; };
    std::vector<const char*> timeframes;
    std::vector<Read> requested;
    std::vector<Own> own;
    const std::vector<Bar>* input = nullptr;
    std::size_t fed = 0;
    std::optional<PineRuntimeSecurityCursor> value, array;

    explicit Requests(std::vector<const char*> each)
        : Chart(true, 128, 135, 119), timeframes(std::move(each)) {}
    void on_source_bar(const Bar& bar) override {
        Chart::on_source_bar(bar);
        if (!value) {
            value.emplace(make_runtime_security_cursor(timeframes.front(), false, false, false));
            array.emplace(make_runtime_security_cursor(timeframes.front(), false, false, true));
        }
        Own now = own.empty() ? Own{} : own.back();
        for (; fed < input->size() && (*input)[fed].timestamp < chart_time_close(); ++fed) {
            const RuntimeContextEvent event{(*input)[fed], fed, fed + 1};
            value->feed(event, [&](const Bar& row, bool) { now.value = row.close; }, [] {});
            array->feed(event, [&](const Bar& row, bool) { now.rows.push_back(row.close); },
                        [&] { now.rows.clear(); });
        }
        now.next = pine_time_offset(bar.timestamp, -1, "", "", "", 0, false);
        own.push_back(now);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int site = 0;
        for (const auto* timeframe : timeframes)
            for (bool lookahead : {false, true})
                register_security_eval(site++, timeframe, input_tf_, lookahead);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        requested.push_back({chart.size(), site, bar, complete});
    }
    // How often the request without lookahead completed this bar on this chart bar.
    std::ptrdiff_t completed(std::size_t at, int site, const Bar& bar) const {
        return std::count_if(requested.begin(), requested.end(), [&](const Read& read) {
            return read.complete && read.chart == at && read.site == site && same(read.bar, bar);
        });
    }
    static bool same(const Bar& a, const Bar& b) {
        return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high && a.low == b.low
            && a.close == b.close && a.volume == b.volume;
    }
};

// Requests read a second feed with prices of its own. Each chart bar takes the
// same part of it, whichever bars the orders are filled on.
void second_feed_beside_finer_bars(bool daily) {
    constexpr auto hour = 60 * minute;
    // A day of the daily chart begins an hour before its first trade. The first and
    // the third bar have no minutes, the last has only its first one. A day
    // without a bar lies before the third: the second bar ends its day early
    // on the hourly chart, and is the last one of its week on the daily one.
    const auto step = daily ? 24 * hour : hour;
    const std::int64_t at[] = {0, step, 2 * step + 24 * hour, 3 * step + 24 * hour};
    const auto label = daily ? 17 * hour : 26 * hour;
    const auto open = daily ? label + hour : label;
    const auto slot = daily ? hour : 10 * minute;      // the bars that fill the orders
    const auto part = daily ? hour : quarter * minute; // the bars of the second feed
    const int parts = daily ? 23 : 4;
    const char* const timeframe = daily ? "1D" : "60";
    const std::vector<Bar> chart{{120, 124, 119, 123, 30, label}, {125, 140, 108, 127, 40, label + at[1]},
        {127, 133, 126, 130, 20, label + at[2]}, {130, 131, 121, 122, 25, label + at[3]}};
    const std::vector<Bar> minutes{{126, 127, 116, 126, 1, open + at[1]}, {126, 130, 125, 129, 2, open + at[1] + slot},
        {129, 130, 118, 120, 3, open + at[1] + 4 * slot}, {120, 122, 119, 121, 1, open + at[1] + 5 * slot},
        {130, 131, 121, 122, 1, open + at[3]}};
    // Five rows come before the chart. Its third bar has none.
    std::vector<Bar> second;
    const auto row = [&](int i, std::int64_t time) {
        const double price = 200 + 3 * i;
        second.push_back({price, price + 2, price - 1, price + 1, 1, time});
    };
    for (int i = -5; i < 0; ++i) row(i, label + i * part);
    for (int day : {0, 1, 3})
        for (int i = 0; i < parts; ++i) row(day * parts + i, open + at[day] + i * part);

    const auto requests = daily ? std::vector<const char*>{"240", "1D", "W"}
                                : std::vector<const char*>{"30", "60", "90", "120", "1D"};
    const auto run = [&](Requests& host, const std::vector<Bar>& input, const char* input_tf) {
        // The last bar of the hourly chart closes with its day.
        host.set_syminfo_session(daily ? "1700-1700:1234567" : "0000-0600:1234567");
        CHECK(host.set_aux_security_feed(second.data(), static_cast<int>(second.size()), daily ? "60" : "15"));
        host.input = &input;
        host.run(input.data(), static_cast<int>(input.size()), input_tf, timeframe, &input == &minutes);
    };
    Requests plain(requests), finer(requests), without(requests);
    run(plain, chart, timeframe);
    finer.set_chart(chart);
    run(finer, minutes, "1");
    for (const auto* host : {&plain, &finer}) {
        if (host->last_run_status() == 0 && host->last_error().empty()) continue;
        ++failures;
        std::fprintf(stderr, "NOT COMPARED %s chart, %s bars: expected success, got status %d: %s\n", timeframe,
                     host == &plain ? "own" : "finer", host->last_run_status(), host->last_error().c_str());
        return;
    }
    // The first request takes the first rows of the chart, the second the
    // chart's own bar where the feed has nothing.
    // expectation corrected: 4 rows from 18:00 -> 3 rows from 17:00, because the days of
    // this chart begin at 17:00, so its hours do too. "On `1700-1700` they count from 17:00,
    // also where nothing trades before 18:00" (docs/pages/magnifier.md).
    const int held = daily ? 3 : 2;
    const double last = 200 + 3 * (held - 1);
    const Bar first{200, last + 2, 199, last + 1, static_cast<double>(held), label};
    for (const auto* host : {&plain, &finer}) {
        if (!count("chart bars", host->chart.size(), chart.size())) return;
        CHECK(host->completed(0, 0, first) == 1);
        CHECK(host->completed(2, 2, chart[2]) == 1);
    }
    if (!count("requested bars", finer.requested.size(), plain.requested.size())) return;
    for (std::size_t i = 0; i < plain.requested.size(); ++i) {
        const auto &got = finer.requested[i], &want = plain.requested[i];
        CHECK(got.chart == want.chart && got.site == want.site && got.complete == want.complete
              && Requests::same(got.bar, want.bar));
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto &got = finer.own[i], &want = plain.own[i];
        CHECK(got.next == want.next);
        // A request made while the script runs moves with the run's own bars,
        // and the first and the third chart bar have none on the finer run.
        if (i % 2) CHECK(!want.rows.empty() && got.rows == want.rows && got.value == want.value);
    }
    // The chart bar's own path meets the limit first, the finer bars the stop.
    if (!count("trade on the chart's path", plain.trade_count(), 1)
        || !count("trade on the finer path", finer.trade_count(), 1)) return;
    CHECK(plain.get_trade(0).entry_price == 12800 * 0.01 && plain.get_trade(0).exit_price == 13500 * 0.01);
    CHECK(finer.get_trade(0).entry_price == 12800 * 0.01 && finer.get_trade(0).exit_price == 11900 * 0.01);

    // Without the chart's bars the run joins them from the finer ones, and these fill the second bar alone.
    // expectation corrected: a refusal -> this bar, because the feed is cut by the chart's bars, "or, where its
    // input is finer than the chart, the bars that the run joins from it" (docs/pages/mtf.md).
    run(without, minutes, "1");
    CHECK(without.last_error().empty());
    if (count("chart bars that the run joins", without.chart.size(), 1))
        CHECK(Requests::same(without.chart[0], {126, 130, 116, 121, 7, label + at[1]}));
}

// The bars of a weekly, a two-week and a two-day chart were handed in. Each one
// opens at its own stamp and is filled on the smaller bars inside it.
void longer_charts_open_at_their_own_stamps() {
    constexpr auto day = 1440 * minute;
    struct Row { const char* timeframe; std::int64_t opens[3], inside[3]; Bar outer; };
    const Row rows[] = {
        // The first week has no minutes. The second trades from its Tuesday on.
        {"1W", {4 * day, 12 * day, 18 * day}, {12 * day, 13 * day, 15 * day},
         {127, 133, 126, 130, 1, 18 * day}},
        // Counted from the year's first Monday, day 4, the second bar goes from
        // day 18 to day 31. It too trades from its Tuesday on.
        {"2W", {4 * day, 19 * day, 32 * day}, {19 * day, 20 * day, 25 * day},
         {127, 133, 126, 130, 1, 32 * day}},
        // Counted from January 1, the bars would open at days 2, 4 and 6. The
        // first price comes an hour late, the last bar has none.
        {"2D", {3 * day, 5 * day, 7 * day}, {5 * day, 5 * day + 60 * minute, 6 * day},
         {120, 124, 119, 123, 1, 3 * day + 60 * minute}},
    };
    for (const auto& row : rows) {
        const std::vector<Bar> chart{{120, 124, 119, 123, 30, row.opens[0]},
            {125, 140, 108, 127, 40, row.opens[1]}, {127, 133, 126, 130, 20, row.opens[2]}};
        std::vector<Bar> minutes{{126, 127, 116, 126, 1, row.inside[0]},
            {126, 130, 125, 129, 2, row.inside[1]}, {129, 130, 118, 120, 3, row.inside[2]}};
        minutes.insert(row.outer.timestamp < row.inside[0] ? minutes.begin() : minutes.end(), row.outer);
        Chart host(true, 128, 135, 119);
        host.set_chart(chart);
        host.run(minutes.data(), static_cast<int>(minutes.size()), "1", row.timeframe, true);
        if (host.last_run_status() != 0 || !host.last_error().empty()) {
            ++failures;
            std::fprintf(stderr, "NOT COMPARED %s chart: expected success, got status %d: %s\n",
                         row.timeframe, host.last_run_status(), host.last_error().c_str());
            continue;
        }
        if (!count("longer chart bars", host.chart.size(), chart.size())
            || !count("trade on a longer chart", host.trade_count(), 1)) continue;
        for (std::size_t i = 0; i < chart.size(); ++i) CHECK(Requests::same(host.chart[i], chart[i]));
        // The chart bar's own path would meet the limit first.
        const auto& trade = host.get_trade(0);
        CHECK(trade.entry_price == 12800 * 0.01 && trade.exit_price == 11900 * 0.01);
        CHECK(trade.entry_time == chart[1].timestamp && trade.exit_time == chart[1].timestamp);
    }
}

struct ChartTicks : Chart {
    std::vector<Bar> reads;
    std::vector<double> fills;
    ChartTicks() : Chart(true, 103, 106, 95) {
        PineStrategyConfig config{};
        config.initial_capital = 1000000;
        config.calc_on_every_history_tick = true;
        config.varip_storage = PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar& bar) override { reads.push_back(bar); }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back(fill.resolved_price);
    }
    bool walked(const char* name, std::size_t expected) {
        if (last_run_status() == 0 && last_error().empty()) return count(name, reads.size(), expected);
        ++failures;
        std::fprintf(stderr, "NOT COMPARED %s: expected success with %zu prices, got %zu (status %d, %s)\n",
                     name, expected, reads.size(), last_run_status(), last_error().c_str());
        return false;
    }
};

void fifteen_second_walk() {
    // Empty pairs add no prices. The pair ending at second 16 belongs
    // to the second chart bar, which opens at 107 before visiting 110.
    const Bar input[] = {
        {100, 100, 100, 100, 1, 0},     {104, 104, 104, 104, 1, 1000},
        {102, 102, 102, 102, 1, 2000},  {99, 99, 99, 99, 1, 3000},
        {101, 101, 101, 101, 1, 4000},  {110, 110, 110, 110, 1, 14000},
        {107, 107, 107, 107, 1, 15000}, {96, 96, 96, 96, 1, 28000},
        {105, 105, 105, 105, 1, 29000},
    };
    ChartTicks ticks;
    ticks.run(input, 9, "1S", "15S", true);
    // expectation corrected: 21 -> 22, because the flat pair has four
    // calculations before the chart jumps to 110 (rules 1 and 24).
    const std::vector<double> quotes = {
        100, 100, 104, 104, 102, 102, 99, 99, 101, 101, 101, 101, 110,
        107, 110, 110, 107, 107, 96, 96, 105, 105,
    };
    if (!ticks.walked("15S walk", quotes.size())) return;
    for (std::size_t i = 0; i < quotes.size(); ++i) {
        CHECK(ticks.reads[i].timestamp == (i < 13 ? 0 : 15000));
        CHECK(ticks.reads[i].close == quotes[i]);
    }
}

void seven_day_walk() {
    // The first four hours include 12:30. The next slot starts at
    // 13:30 and ends at the session close.
    constexpr auto open = (9 * 60 + 30) * minute;
    constexpr auto hour = 60 * minute;
    // The first hour of the next year ends the bar. Its own bar is unfinished.
    const Bar input[] = {{100, 106, 99, 102, 1, open},
                         {102, 111, 97, 109, 1, open + 3 * hour},
                         {108, 110, 100, 101, 1, open + 4 * hour},
                         {101, 104, 92, 94, 1, open + 6 * hour},
                         {94, 94, 94, 94, 1, open + 365 * 24 * hour}};
    ChartTicks ticks;
    ticks.set_syminfo_session("0930-1600");
    ticks.run(input, 5, "60", "7D", true);
    const std::vector<double> quotes = {100, 97, 111, 109, 108, 110, 92, 94};
    if (!ticks.walked("7D walk", quotes.size())) return;
    for (std::size_t i = 0; i < quotes.size(); ++i) CHECK(ticks.reads[i].close == quotes[i]);
}

void crossing_bar_ends_in_the_second_chart() {
    const auto check = [](const std::vector<Bar>& bars, const char* tf, int crossing, int second) {
        const auto n = static_cast<int>(bars.size());
        const auto path = tradingview_magnifier_bars(bars.data(), n, tf, "15", "24x7", "UTC");
        if (!count("crossing path", path.size(), 15)) return;
        CHECK(path[7].timestamp == quarter * minute);
        CHECK(path[7].open == bars[crossing].open);
        struct Walk : Chart {
            Walk() : Chart(true, 0, 0, 0) {}
            std::vector<std::int64_t> owners;
            void on_source_bar(const Bar& bar) override { chart.push_back(bar); }
            void on_native_sub_bar(const Bar&, const NativeDecisionContext& context) override {
                owners.push_back(context.script_bar_open_ms);
            }
        } ticks;
        ticks.run(bars.data(), n, tf, "15", true);
        CHECK(ticks.last_error().empty() && ticks.last_run_status() == 0);
        if (!count("crossing owners", ticks.owners.size(), path.size())) return;
        CHECK(ticks.owners[6] == 0 && ticks.owners[7] == quarter * minute);
        if (!count("crossing chart", ticks.chart.size(), 2)) return;
        CHECK(ticks.chart.front().close == bars[second - 1].close);
        CHECK(ticks.chart.back().open == bars[second].open);
    };
    check(feed(0, 30, 2), "2", 7, 7);
    check(feed(0, 30), "1", 14, 15);
}

void sparse_history_walk_at_session_close() {
    ChartTicks ticks;
    ticks.set_syminfo_session("0013-0108");
    const auto bars = feed(13, 55, 10);
    const Bar input[] = {bars[0], bars[1], bars[3], bars[4], bars[5]};
    ticks.run(input, 5, "10", "60", true);
    CHECK(ticks.last_error().empty() && ticks.last_run_status() == 0);
    if (!count("supplied bars across a gap", ticks.children.size(), 5)) return;
    for (std::size_t i = 0; i < ticks.children.size(); ++i)
        CHECK(ticks.children[i] == input[i].timestamp);
}

void dated_history_walk() {
    constexpr auto day = 1440 * minute;
    constexpr auto label = day + 17 * 60 * minute;
    constexpr auto open = label + 60 * minute;
    ChartTicks ticks;
    // The session names all seven days: the dates here fall on a Friday and
    // a Saturday, and this test is about the walk, not the weekend.
    ticks.set_syminfo_session("1800-1700:1234567");
    const Bar chart{126, 133, 120, 132, 20, label};
    ticks.set_chart({chart});
    const Bar prices[] = {{124, 130, 121, 129, 8, open}};
    ticks.run(prices, 1, "1", "1D", true);
    CHECK(ticks.last_error().empty());
    const auto& coverage = ticks.history_tick_coverage();
    // expectation corrected: 5 -> 6, because every tick includes
    // the smaller close at 129 and the chart close at 132 (rule 24).
    if (!count("dated coverage", coverage.size(), 1)
        || !count("dated calculations", ticks.reads.size(), 6)) return;
    CHECK(coverage[0].chart_open_ms == label && coverage[0].bodies == 6);
    CHECK(coverage[0].actual_points == 6 && coverage[0].required_points == 6);
    const double quotes[] = {126, 124, 121, 130, 129, 132};
    // expectation corrected: 20 at each -> the volume so far, because the chart's own opening
    // comes before any volume, each price of the smaller bar brings a quarter of its 8, and
    // the last calculation reads the chart bar's 20 (recorded on TradingView).
    const double volumes[] = {0, 2, 4, 6, 8, 20};
    for (std::size_t i = 0; i < ticks.reads.size(); ++i) {
        CHECK(ticks.reads[i].timestamp == label && ticks.reads[i].close == quotes[i]);
        CHECK(ticks.reads[i].volume == volumes[i]);
    }
    // The closing calculation reads the chart bar's own low and high as well.
    CHECK(ticks.reads.back().low == 120 && ticks.reads.back().high == 133);
}

void history_and_coverage_share_the_daily_clock() {
    constexpr auto day = 1440 * minute;
    constexpr auto label = day + 17 * 60 * minute;
    constexpr auto open = label + 60 * minute;
    // The fourth day ends the third one and is unfinished itself.
    const Bar input[] = {{100, 102, 98, 101, 1, open},
                         {101, 111, 99, 109, 2, open + day},
                         {109, 115, 108, 114, 3, open + 2 * day},
                         {114, 114, 114, 114, 1, open + 3 * day}};
    const Bar request{150, 155, 140, 151, 30, label + day};
    // The daily tape dates the bar in the break before the first
    // trade. A request provides that date, not its price or volume.
    // The session names all seven days: the dates here fall on a Friday and
    // a Saturday, and this test is about the walk, not the weekend.
    for (bool outer_rows : {false, true}) {
        ChartTicks ticks;
        ticks.set_syminfo_session("1800-1700:1234567");
        CHECK(ticks.set_native_security_feed("D", &request, 1));
        if (outer_rows)
            ticks.set_chart({{100, 102, 98, 101, 10, label}, {109, 115, 108, 114, 30, label + 2 * day}});
        ticks.run(input, 4, "1", "1D", true);
        CHECK(ticks.last_error().empty());
        const auto& coverage = ticks.history_tick_coverage();
        if (!count("daily coverage", coverage.size(), 3)
            || !count("daily calculations", ticks.reads.size(), 12)) continue;
        CHECK(coverage[1].chart_open_ms == request.timestamp && coverage[1].bodies == 4);
        for (int i = 4; i < 8; ++i) CHECK(ticks.reads[i].timestamp == request.timestamp);
        const auto& middle = ticks.reads[7];
        CHECK(middle.open == 101 && middle.high == 111 && middle.low == 99
              && middle.close == 109 && middle.volume == 2);
        const auto outer = outer_rows ? label : open;
        CHECK(coverage.front().chart_open_ms == outer && coverage.back().chart_open_ms == outer + 2 * day);
        CHECK(ticks.reads.front().timestamp == outer && ticks.reads.back().timestamp == outer + 2 * day);
    }
}

void chart_rows_do_not_redate_other_days() {
    constexpr auto day = 1440 * minute;
    constexpr auto open = day + 18 * 60 * minute;
    constexpr auto middle = open + day - 60 * minute;
    const Bar inputs[] = {{80, 83, 78, 81, 3, open},
                          {81, 86, 80, 85, 4, open + day},
                          {85, 88, 84, 86, 5, open + 2 * day}};
    const Bar request{150, 155, 140, 151, 30, middle};
    // The session names all seven days: the dates here fall on a Friday and
    // a Saturday, and this test is about the walk, not the weekend.
    for (bool complete : {false, true}) {
        Chart host(true, 200, 210, 190);
        host.set_syminfo_session("1800-1700:1234567");
        CHECK(host.set_native_security_feed("D", &request, 1));
        std::vector<Bar> chart{{80, 83, 78, 82, 6, open}};
        if (complete) chart.push_back({81, 86, 80, 85, 4, middle});
        chart.push_back({85, 88, 84, 87, 10, open + 2 * day});
        host.set_chart(chart);
        host.run(inputs, 3, "1", "1D", true);
        CHECK(host.last_error().empty());
        if (!count("dated chart rows", host.chart.size(), 3)) continue;
        CHECK(host.chart.front().timestamp == open && host.chart.front().close == 82);
        CHECK(host.chart[1].timestamp == middle && host.chart[1].close == 85 && host.chart[1].volume == 4);
        CHECK(host.chart.back().timestamp == open + 2 * day && host.chart.back().close == 87);
    }
}

void fill_calculation_reads_the_chart() {
    struct Filled : Chart {
        Filled() : Chart(true, 0, 0, 0) {
            PineStrategyConfig config{};
            config.initial_capital = 1000000;
            config.calc_on_order_fills = true;
            config.src_series_active = true;
            configure_pine_strategy(config);
        }
        void on_source_bar(const Bar& bar) override {
            chart.push_back(bar);
            if (chart.size() == 1) strategy_entry("open", true, na<double>(), na<double>(), 1);
        }
    };
    constexpr auto day = 1440 * minute;
    const Bar input[] = {{60, 63, 58, 61, 7, day}, {61, 65, 60, 64, 4, 2 * day}};
    const Bar finished{61, 67, 59, 63, 32, 2 * day};
    for (bool magnified : {false, true}) {
        Filled host;
        host.set_chart({input[0], finished});
        host.run(input, 2, "1", "1D", magnified);
        CHECK(host.last_error().empty());
        // First close, opening fill, second close.
        if (!count("calculations with one opening fill", host.chart.size(), 3)) continue;
        const auto& reply = host.chart[1];
        CHECK(reply.timestamp == finished.timestamp && reply.open == finished.open);
        CHECK(reply.high == finished.high && reply.low == finished.low);
        CHECK(reply.close == finished.close && reply.volume == finished.volume);
        CHECK(host.chart.back().volume == reply.volume);
    }
}

void history_order_uses_the_volume_so_far() {
    struct Buyer : ChartTicks {
        int submissions = 0;
        void on_source_bar(const Bar& bar) override {
            ChartTicks::on_source_bar(bar);
            if (reads.size() == 5 && bar.volume > 10) {
                ++submissions;
                strategy_entry("volume", true, na<double>(), na<double>(), 1);
            }
        }
    };
    constexpr auto day = 1440 * minute;
    const Bar first{100, 102, 98, 101, 10, day};
    // The second day has one minute, and the two disagree on the volume.
    // expectation corrected: the day's own volume decides -> the volume so far decides, because
    // the opening reads a quarter of the minute's, and only the last calculation reads the
    // day's (recorded on TradingView). A quarter of 48 is more than 10, a quarter of 8 is not.
    for (double volume : {8.0, 48.0}) {
        Buyer ticks;
        ticks.set_chart({first, {101, 104, 99, 102, 20, 2 * day}});
        const Bar minutes[] = {first, {101, 104, 99, 102, volume, 2 * day}};
        ticks.run(minutes, 2, "1", "1D", true);
        CHECK(ticks.last_error().empty());
        const int orders = volume == 8 ? 0 : 1;
        CHECK(ticks.submissions == orders);
        if (!count("history volume calculations", ticks.reads.size(), 8)
            || !count("conditional buys", ticks.fills.size(), orders)) continue;
        CHECK(ticks.physical_position().lot_count == orders);
        if (orders) CHECK(ticks.fills.front() == 101);
        for (std::size_t i = 4; i < 7; ++i) CHECK(ticks.reads[i].volume == (i - 3) * volume / 4);
        CHECK(ticks.reads[7].volume == 20);
    }
}

void chart_openings_survive_a_missing_middle_row() {
    // Both outer days have their own opening print in either run.
    constexpr auto day = 1440 * minute;
    const Bar input[] = {{100, 102, 98, 101, 1, day},
                         {101, 111, 99, 109, 2, 2 * day},
                         {109, 115, 108, 114, 3, 3 * day}};
    for (bool complete : {false, true}) {
        ChartTicks ticks;
        std::vector<Bar> chart{{99, 102, 98, 101, 10, day}};
        if (complete) chart.push_back(input[1]);
        chart.push_back({110, 115, 108, 114, 30, 3 * day});
        ticks.set_chart(chart);
        ticks.run(input, 3, "1", "1D", true);
        CHECK(ticks.last_error().empty());
        if (!count("chart calculations", ticks.reads.size(), 14)) continue;
        CHECK(ticks.reads.front().timestamp == day && ticks.reads.front().open == 99);
        CHECK(ticks.reads.back().timestamp == 3 * day && ticks.reads.back().open == 110);
        // expectation corrected: 10 -> 0, because the chart's own opening comes before any
        // volume (recorded on TradingView).
        CHECK(ticks.reads.front().volume == 0 && ticks.reads.back().volume == 30);
        const auto& middle = ticks.reads[8];
        CHECK(middle.timestamp == 2 * day && middle.open == 101 && middle.high == 111
              && middle.low == 99 && middle.close == 109 && middle.volume == 2);
    }
}

void recorded_series_keep_the_input_chart() {
    struct Capture : Chart {
        Capture() : Chart(true, 0, 0, 0) {}
        void on_source_bar(const Bar& bar) override { chart.push_back(bar); }
    } host;
    const Bar input{70, 74, 68, 73, 5, 15 * minute};
    const double recorded = 72;
    // A recorded series belongs to a request, whatever its name is.
    for (const auto* key : {"chart.open", "chart.high", "chart.low", "chart.close", "chart.volume"})
        CHECK(host.set_recorded_series(key, &input.timestamp, &recorded, 1));
    // Equal intervals give one callback for this one input bar. Nobody gave
    // the chart's own bars, so every field comes from the input.
    host.run(&input, 1, "15", "15", false);
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: expected input chart, got status %d: %s\n",
                     __func__, host.last_run_status(), host.last_error().c_str());
        return;
    }
    if (!count("input chart callbacks", host.chart.size(), 1)) return;
    const auto& got = host.chart.front();
    CHECK(got.timestamp == input.timestamp && got.open == input.open && got.high == input.high
          && got.low == input.low && got.close == input.close && got.volume == input.volume);
}

void passthrough_reads_each_chart_stamp() {
    // Two raw labels in the same calendar interval are two script bars.
    const Bar input[] = {{70, 72, 68, 71, 4, 0}, {71, 74, 70, 73, 5, minute}};
    Chart host(true, 200, 210, 190);
    host.set_chart({{70, 73, 68, 72, 6, 0}, {72, 76, 70, 75, 7, minute}});
    host.run(input, 2, "15", "15", false);
    CHECK(host.last_error().empty());
    if (!count("passthrough script bars", host.chart.size(), 2)) return;
    CHECK(host.chart[0].timestamp == 0 && host.chart[0].close == 72);
    CHECK(host.chart[1].timestamp == minute && host.chart[1].close == 75);
}

void flat_hour_keeps_its_reply() {
    struct Buyer : ChartTicks {
        void on_source_bar(const Bar& bar) override {
            ChartTicks::on_source_bar(bar);
            if (reads.size() == 1) strategy_entry("buy", true, na<double>(), na<double>(), 1);
        }
    } ticks;
    constexpr auto day = 1440 * minute;
    ticks.set_chart({{100, 106, 100, 105, 50, day}});
    const Bar prices[] = {{100, 100, 100, 100, 0, day}, {105, 106, 104, 105, 8, day + 60 * minute}};
    ticks.run(prices, 2, "1", "1D", true);
    CHECK(ticks.last_error().empty());
    if (!count("flat hour and traded hour", ticks.reads.size(), 8)
        || !count("market order on flat open", ticks.fills.size(), 1)) return;
    CHECK(ticks.fills.front() == 100);
    // expectation corrected: 50 -> 0, because the flat hour has no volume. The first price of
    // the next one brings a quarter of its 8 (recorded on TradingView).
    CHECK(ticks.reads.front().volume == 0 && ticks.reads[4].volume == 2);
    CHECK(ticks.reads[3].close == 100 && ticks.reads[4].close == 105);
}

void chart_edges_replace_minute_edges() {
    // A crossing pair opens at 100. The chart also opens at 100, but
    // its first minute opens at 105. The previous chart closes at 100
    // even though the first minute of the crossing closes at 104.
    const Bar left{100, 104, 100, 100, 15, 0};
    const Bar right{100, 106, 99, 101, 15, 15 * minute};
    std::vector<Bar> prices;
    for (int i = 0; i < 30; ++i) prices.push_back({100, 100, 100, 100, 1, i * minute});
    prices[14] = {100, 104, 100, 104, 1, 14 * minute};
    prices[15] = {105, 106, 99, 100, 1, 15 * minute};
    prices[29] = {100, 101, 100, 101, 1, 29 * minute};
    std::vector<std::int64_t> slots;
    for (int i = 0; i < 30; i += 2) slots.push_back((i == 14 ? 15 : i) * minute);
    // Neither 104 nor 105 should be an extra halt. The buy stop trades
    // on the way to 106, not at the first minute's 105.
    Chart(true, 103, 106, 95).check(
        {left, right}, prices, slots, 10300, 10600, 10600, 10300, "15", "15");
    ChartTicks ticks;
    ticks.set_chart({left, right});
    ticks.run(prices.data(), static_cast<int>(prices.size()), "1", "15", true);
    CHECK(ticks.last_error().empty());
    const auto& coverage = ticks.history_tick_coverage();
    if (!count("crossing chart bars", coverage.size(), 2)
        || !count("crossing executions", ticks.reads.size(), 60)) return;
    CHECK(coverage[0].actual_points == 28 && coverage[0].bodies == 28);
    CHECK(coverage[1].actual_points == 32 && coverage[1].bodies == 32);
    CHECK(ticks.reads[27].close == 100 && ticks.reads[28].close == 100 && ticks.reads[29].close == 99);
    for (const auto& bar : ticks.reads) CHECK(bar.close != 104 && bar.close != 105);
}

} // namespace

int main() {
    history_and_coverage_share_the_daily_clock();
    chart_rows_do_not_redate_other_days();
    fill_calculation_reads_the_chart();
    history_order_uses_the_volume_so_far();
    chart_openings_survive_a_missing_middle_row();
    recorded_series_keep_the_input_chart();
    passthrough_reads_each_chart_stamp();
    hours_after_an_early_close();
    flat_hour_keeps_its_reply();
    fifteen_second_walk();
    seven_day_walk();
    crossing_bar_ends_in_the_second_chart();
    sparse_history_walk_at_session_close();
    dated_history_walk();
    chart_mark_with_a_sparse_request();
    second_feed_beside_finer_bars(false);
    second_feed_beside_finer_bars(true);
    longer_charts_open_at_their_own_stamps();
    chart_edges_replace_minute_edges();
    chart_prints_around_smaller_bars();
    daily_walk();
    clocks();
    session_walk(15 * 60);
    session_walk(24 * 60 + 8 * 60 + 45);
    unmeasured_edges();
    return failures != 0;
}
