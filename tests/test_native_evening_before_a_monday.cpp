// The evening that opens Monday's trading day, as a C++ program meets it.
//
// A market trades from 19:00 to 07:45 and from 08:30 to 13:20. It opens on
// Sunday's evening and has no bars on Friday's. The data hold a Friday by day,
// the five trading dates behind it and the Monday after them. The clock goes
// forward on the second Sunday.
//
// Source of every expected value: docs/pages/native-engine.md, "Session strings":
// "Windows joined by a comma lie on one grid: a day's bars count from that start,
// over the break"; "Split by a comma and without named days, each window opens on
// its own days, Monday to Friday. An evening in front of a day part opens on
// Friday and on Sunday alike, and both belong to Monday. A program's day, week or
// month that begins there opens on Friday's evening only if that has a bar, else on
// Sunday's"; and "`U` alone shuts Friday's". The bars of a day follow "Bars outside the hours":
// `spec.session_kind = "regular"` leaves those out. Version 1.16.0 gives the same
// marks for the hours without named days. That a run says when its hours name no
// days: docs/pages/report-schema.md, `session_days_not_named`.
#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr const char* zone = "America/Chicago";
constexpr std::int64_t quarter = 15 * 60000;

int failures = 0;

void same(const std::string& row, const std::string& got, const std::string& want) {
    if (got == want) return;
    ++failures;
    std::printf("FAIL %s: got '%s', expected '%s'\n", row.c_str(), got.c_str(), want.c_str());
}

// A clock time so many days after Friday, February 28, 2025.
std::int64_t at(int days, int hhmm) {
    const auto date = native_calendar::native_civil_date(native_calendar::native_civil_days(2025, 2, 28) + days);
    const auto time = native_calendar::resolve_civil(zone, static_cast<int>(date.year), date.month, date.day,
                                                     hhmm / 100, hhmm % 100);
    return time ? time->epoch_ms : 0;
}

struct Program final : NativeStrategyHost {
    // One letter for each bar: "(" opens a trading day, ")" closes it, "-" lies
    // inside it, and "x" is outside the hours.
    std::string marks;
    std::string days;  // how many inputs each bar of a day holds
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        marks += !context.in_session ? 'x'
            : context.opens_session_day ? '(' : context.closes_session_day ? ')' : '-';
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
        days += ' ' + std::to_string(static_cast<int>(bar.volume));
    }
};

NativeRunSpec settings(const std::string& hours, const char* script) {
    NativeRunSpec spec;
    spec.identity = {"evening-before-a-monday", 1};
    spec.input_tf = "15";
    spec.script_tf = script;
    spec.tickerid = "TEST:EVENING";
    spec.timezone = zone;
    spec.session = hours;
    spec.session_kind = "regular";
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 1;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    NativeTimeframeSubscription daily;
    daily.tf = "1D";
    spec.subscriptions.push_back(daily);
    return spec;
}

// Bars of an hour: thirteen of a night and six of the day part behind it. Bars of
// four hours: three of the night, one over the break and one of the day part.
// Named days open each window on its own day, so Sunday's evening lies outside
// them, and Monday begins with its day part. A stream takes the bars of that
// evening all the same, and marks them as a batch does.
void sundays_evening_opens_monday() {
    std::vector<Bar> bars;
    const auto add = [&](std::int64_t from, std::int64_t until) {
        for (auto time = from; time < until; time += quarter) bars.push_back({100, 100, 100, 100, 1, time});
    };
    add(at(0, 830), at(0, 1320));
    for (const int date : {3, 4, 5, 6, 7, 10}) {
        add(at(date - 1, 1900), at(date, 745));
        add(at(date, 830), at(date, 1320));
    }
    const std::string hourly = '(' + std::string(17, '-') + ')', four_hours = "(---)";
    struct Row {
        const char *hours, *script;
        std::string friday, monday, other;
        const char* days;
        bool named;  // whether they name their days
        // "Bars on the grid of a chart": there "a night apart from the day counts on every date"
        // under the word "regular", though the program's own bars of Sunday's evening lie outside.
        bool grid = false;
    };
    const Row rows[] = {
        {"1900-0745,0830-1320", "60", "(----)", hourly, hourly, " 20 71 71 71 71 71 71", false},
        {"1900-0745,0830-1320", "240", "()", four_hours, four_hours, " 20 71 71 71 71 71 71", false},
        {"1900-0745,0830-1320:23456", "60", "(----)", std::string(13, 'x') + "(----)", hourly,
         " 20 20 71 71 71 71 20", true},
        {"1900-0745,0830-1320:23456", "240", "()", "xxx()", four_hours, nullptr, true},
        {"1900-0745,0830-1320:23456", "60", "(----)", std::string(13, 'x') + "(----)", hourly,
         " 20 71 71 71 71 71 71", true, true},
    };
    constexpr int over_a_weekend = 20 + 71;
    for (const Row& row : rows) {
        // With so many bars a stream begins: with one, or with the Friday and the Monday. Without any it is a batch.
        for (const int history : {0, 1, over_a_weekend}) {
            const auto name = std::string(row.hours) + ", bars of " + row.script
                + (history ? ", stream behind " + std::to_string(history) : ", batch")
                + (row.grid ? ", on the grid of a chart" : "");
            Program program;
            auto spec = settings(row.hours, row.script);
            spec.series_on_chart_grid = row.grid;
            bool ok = program.configure_native(spec).status == NativeSetupStatus::Applied;
            if (ok && !history) program.run(bars.data(), static_cast<int>(bars.size()));
            if (history) {
                ok = ok && program.stream_begin(bars.data(), history, spec.input_tf, spec.script_tf);
                for (auto k = static_cast<std::size_t>(history); k < bars.size(); ++k)
                    ok = ok && program.stream_push_bar(bars[k]);
                ok = ok && program.stream_end(false);
            }
            same(name + ", the run", ok ? program.last_error() : "stopped: " + program.last_error(), "");
            same(name + ", marks", program.marks,
                 row.friday + row.monday + row.other + row.other + row.other + row.other + row.monday);
            if (row.days) same(name + ", inputs of each day", program.days, row.days);
            same(name + ", warnings", strategy_get_run_warnings(static_cast<BacktestEngine*>(&program)),
                 row.named ? "[]" : "[{\"args\":{\"session\":\"1900-0745,U0830-1320\"},"
                                    "\"code\":\"session_days_not_named\"}]");
        }
    }
}

// A bar of four hours opens in that night at 7:00 and goes on over the break into the
// day. It is no gap, neither among the bars that a stream begins with nor later.
void a_bar_goes_on_over_the_break() {
    std::vector<Bar> bars{{100, 100, 100, 100, 1, at(0, 1100)}};
    for (const int date : {3, 4}) {
        for (const int time : {1900, 2300}) bars.push_back({100, 100, 100, 100, 1, at(date - 1, time)});
        for (const int time : {300, 700, 1100}) bars.push_back({100, 100, 100, 100, 1, at(date, time)});
    }
    for (const bool history : {true, false}) {
        Program program;
        auto spec = settings("1900-0745,0830-1320:23456", "240");
        spec.input_tf = "240";
        bool ok = program.configure_native(spec).status == NativeSetupStatus::Applied;
        const auto known = history ? bars.size() : std::size_t{1};
        ok = ok && program.stream_begin(bars.data(), static_cast<int>(known), spec.input_tf, spec.script_tf);
        for (auto k = known; k < bars.size(); ++k) ok = ok && program.stream_push_bar(bars[k]);
        same(std::string("bars of four hours, ") + (history ? "in the history" : "live"),
             ok ? "" : "stopped: " + program.last_error(), "");
    }
}

// Bars are missing from 22:00 on, in the night before the Monday and in the one before the
// Tuesday behind it. A stream says so in the same words, for the bars that it begins with
// and for those that come later. expectation corrected: the same words -> the same but for
// the date of the day off in them, because they name it now: that of the trading day, which
// opens on the evening before.
void a_missing_bar_is_named_on_both_evenings() {
    const std::string gap = "in-session gap: the first missing bar opens at ";
    for (const bool history : {true, false}) {
        const std::string name = history ? "a gap in the history" : "a gap in the stream";
        std::string words[2];
        for (const int date : {3, 4}) {
            std::vector<Bar> bars;
            const auto add = [&](std::int64_t from, std::int64_t until) {
                for (auto time = from; time < until; time += quarter) bars.push_back({100, 100, 100, 100, 1, time});
            };
            add(at(0, 830), at(0, 1320));
            for (int day = 3; day <= date; ++day) {
                add(at(day - 1, 1900), day < date ? at(day, 745) : at(day - 1, 2200));
                add(at(day, 830), at(day, 1320));
            }
            Program program;
            const auto spec = settings("1900-0745,0830-1320:23456", "60");
            bool ok = program.configure_native(spec).status == NativeSetupStatus::Applied;
            const auto known = history ? bars.size() : std::size_t{1};
            ok = ok && program.stream_begin(bars.data(), static_cast<int>(known), spec.input_tf, spec.script_tf);
            for (auto k = known; k < bars.size(); ++k) ok = ok && program.stream_push_bar(bars[k]);
            const auto text = program.last_error();
            const auto place = text.find(gap);
            const auto evening = date == 3 ? "2025-03-02" : "2025-03-03";
            same(name + ", the run of " + evening, ok ? "goes on" : "stopped", "stopped");
            const auto said = place == text.npos ? text : text.substr(place + gap.size());
            same(name + ", the bar", said.substr(0, 16), evening + std::string(" 22:00"));
            words[date - 3] = said.size() > 16 ? said.substr(16) : said;
            const auto off = std::to_string(20250300 + date) + "=DAYOFF";
            const auto named = words[date - 3].find(off);
            same(name + ", the day off that it names", named == text.npos ? words[date - 3] : off, off);
            if (named != text.npos) words[date - 3].erase(named, off.size());
        }
        same(name + ", the words behind it", words[0], words[1]);
    }
}

// One market trades on Sunday's evening and one on Friday's. Each run has a Friday by
// day and the September of 2025 behind it, which begins on a Monday. So the second
// day, the second week and the second month of a run open on the same evening.
struct Openings final : NativeStrategyHost {
    const std::int64_t friday = at(182, 1900), sunday = at(184, 1900);
    std::string evenings;  // "F" or "S" for each time given that is one of the two
    void note(std::int64_t time) {
        if (time == friday) evenings += 'F';
        if (time == sunday) evenings += 'S';
    }
    void on_native_bar_open(const Bar&, const NativeDecisionContext& now) override {
        note(now.script_interval.open_ms);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& now) override {
        note(now.script_interval.open_ms);
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& now) override {
        note(now.interval.open_ms);
        note(bar.timestamp);
    }
};

void a_bar_opens_on_the_evening_that_trades() {
    const struct {
        const char *input, *script;
        std::vector<const char*> series;
    } rows[] = {
        {"15", "1D", {"1D", "1W", "1M"}}, {"15", "1D", {}}, {"15", "1W", {}}, {"15", "1M", {}},
        // Bars of a day carry the time of the evening that trades.
        {"1D", "1D", {"1W", "1M"}}, {"1D", "1D", {}},
    };
    const auto weekend = at(182, 1900);
    for (const char evening : {'S', 'F'}) {
        std::vector<std::int64_t> quarters, days{at(181, 1900)};
        const auto add = [&](std::int64_t from, std::int64_t until) {
            for (auto time = from; time < until; time += quarter) quarters.push_back(time);
        };
        add(at(182, 830), at(182, 1320));
        for (int date = 185; date <= 214; ++date) {
            const int weekday = (date - 185) % 7;  // 0 is Monday
            if (weekday > 4) continue;
            const int before = weekday || evening == 'S' ? date - 1 : date - 3;
            days.push_back(at(before, 1900));
            add(at(before, 1900), at(before + 1, 745));
            add(at(date, 830), at(date, 1320));
        }
        for (const auto& row : rows) {
            std::vector<Bar> bars;
            int history = 0;  // the Friday by day
            for (const auto time : row.input == std::string("1D") ? days : quarters) {
                bars.push_back({100, 100, 100, 100, 1, time});
                if (time < weekend) ++history;
            }
            for (const std::string way : {"batch", "stream", "trades"}) {
                if (way == "trades" && !row.series.empty()) continue;  // a run on trades takes no series
                auto spec = settings("1900-0745,0830-1320", row.script);
                spec.input_tf = row.input;
                // With bars for quiet intervals, Friday's evening has bars without a trade.
                spec.quiet_interval_bars = false;
                spec.subscriptions.clear();
                for (const char* period : row.series) {
                    NativeTimeframeSubscription series;
                    series.tf = period;
                    spec.subscriptions.push_back(series);
                }
                Openings program;
                bool ok = program.configure_native(spec).status == NativeSetupStatus::Applied;
                if (ok && way == "batch") {
                    program.run(bars.data(), static_cast<int>(bars.size()));
                } else if (ok) {
                    ok = program.stream_begin(bars.data(), history, spec.input_tf, spec.script_tf);
                    if (way == "stream") {
                        for (auto k = static_cast<std::size_t>(history); k < bars.size(); ++k)
                            ok = ok && program.stream_push_bar(bars[k]);
                    } else {
                        for (const auto time : quarters)
                            if (time >= weekend) ok = ok && program.stream_push_tick({time, 0, 100, 1});
                        ok = ok && program.stream_advance_time(at(214, 1900));
                    }
                    ok = ok && program.stream_end(false);
                }
                const auto name = std::string(evening == 'S' ? "Sunday's" : "Friday's") + " evening trades, bars of "
                    + row.input + " into " + row.script + ", " + std::to_string(row.series.size()) + " series, " + way;
                same(name + ", the run", ok ? program.last_error() : "stopped: " + program.last_error(), "");
                // A bar of the program says it as it opens and as it closes, one of
                // a series by its interval and by its own time.
                same(name + ", opens", program.evenings, std::string(2 + 2 * row.series.size(), evening));
            }
        }
    }
}

// The calendar's own functions give the same answer for the hours that the run
// shows: a Friday's evening, that Saturday by day, Sunday's evening, Monday by day.
void the_calendar_says_the_same() {
    const struct { const char *hours, *shown, *open; } rows[] = {
        {"1900-0745,0830-1320", "1900-0745,U0830-1320", "yes no yes yes"},
        {"1900-0745,0830-1320:23456", "1900-0745U0830-1320:23456", "yes no no yes"},
        {"1900-0745U0830-1320", "1900-0745U0830-1320", "no no yes yes"},
        // The same evening, written behind the day part. expectation corrected: shut on Sunday -> open, because
        // "a part over midnight ends on its trading date, wherever it stands in the text" ("Session strings").
        {"0830-1320,1900-0745", "0830-1320,U1900-0745", "yes no yes yes"},
        {"24x7", "24x7", "yes yes yes yes"},
    };
    for (const auto& row : rows) {
        Program program;
        const bool ok = program.configure_native(settings(row.hours, "60")).status == NativeSetupStatus::Applied;
        const std::string shown = ok ? program.native_state().spec->session : "refused: " + program.last_error();
        same(std::string(row.hours) + ", shown", shown, row.shown);
        const auto calendar = native_calendar::parse_session(shown, zone);
        std::string open;
        for (const auto time : {at(7, 1900), at(8, 900), at(9, 1900), at(10, 900)})
            open += std::string(open.empty() ? "" : " ")
                + (calendar && native_calendar::in_session(*calendar, time) ? "yes" : "no");
        same(std::string(row.hours) + ", open", open, row.open);
    }
}

}  // namespace

int main() {
    sundays_evening_opens_monday();
    a_bar_goes_on_over_the_break();
    a_missing_bar_is_named_on_both_evenings();
    a_bar_opens_on_the_evening_that_trades();
    the_calendar_says_the_same();
    if (!failures) std::printf("test_native_evening_before_a_monday: ok\n");
    return failures ? 1 : 0;
}
