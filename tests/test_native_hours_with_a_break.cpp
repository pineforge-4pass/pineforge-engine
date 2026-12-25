// The bars of a program's trading hours with a break.
//
// Source of every expected value: docs/pages/native-engine.md, "Calendar,
// session, timeframes, warmup": "The first declared window start is the
// civil-cycle origin. Windows joined by a comma lie on one grid", with the
// hours for which the comma stays, and "Hours that name no days mean Monday to
// Friday"; and "Delivery": a series bar comes on its
// last contributing input, "a bucket the session close or a break in the
// session clips short of its nominal end included". Version 1.16.0 gives the
// same bars.
//
// The input bar k stands still at k, an offset from 100. Every trade runs long
// and as its mirror image.
#include <pineforge/native_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr std::int64_t minute = 60000, day = 1440 * minute;
constexpr std::int64_t friday = 1735862400000LL, monday = friday + 3 * day;  // January 3, 2025

int failures = 0;

void expect(bool holds, const std::string& row) {
    if (holds) return;
    ++failures;
    std::printf("FAIL %s\n", row.c_str());
}

template <typename T>
void same(const std::string& row, const std::vector<T>& got, const std::vector<T>& want) {
    if (got == want) return;
    ++failures;
    std::printf("FAIL %s: got", row.c_str());
    for (const T& value : got) std::printf(" %g", static_cast<double>(value));
    std::printf(", expected");
    for (const T& value : want) std::printf(" %g", static_cast<double>(value));
    std::printf("\n");
}

struct Program final : NativeStrategyHost {
    int way = 1;
    std::size_t buy_after = 0;
    bool in_session = true;
    std::int64_t date = monday;
    std::string hours;  // as the run's settings show them
    std::vector<double> closes, paid;
    std::vector<std::int64_t> opens;   // in minutes of `date`
    std::vector<std::int64_t> series;  // the morning's: each bar's opening, then its input
    bool confirmed = true;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        closes.push_back(way * (bar.close - 100));
        opens.push_back((context.coordinate.open_ms - date) / minute);
        in_session = in_session && context.in_session;
        if (closes.size() == buy_after) (void)submit({no::Transact{1.0 * way}, "open", ""});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext&) override {
        paid.push_back(way * (fill.resolved_price - 100));
    }
    void on_native_timeframe_bar(const Bar&, const NativeTimeframeBarContext& context) override {
        const auto opening = (context.interval.open_ms - date) / minute;
        if (opening >= 12 * 60) return;
        series.push_back(opening);
        series.push_back((context.delivered_at_ms - date) / minute);
        confirmed = confirmed && context.completion == NativeCompletionKind::Confirmed;
    }
};

NativeRunSpec settings(const std::string& hours, const char* input, const char* script) {
    NativeRunSpec spec;
    spec.identity = {"hours-with-a-break", 1};
    spec.input_tf = input;
    spec.script_tf = script;
    spec.tickerid = "TEST:HOURS";
    spec.timezone = "UTC";
    spec.session = hours;
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 1;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    return spec;
}

void drive(const std::string& row, Program& program, const NativeRunSpec& spec,
           const std::vector<int>& inputs, bool live) {
    std::vector<Bar> bars;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        const double price = 100 + program.way * static_cast<double>(k);
        bars.push_back({price, price, price, price, 1, program.date + inputs[k] * minute});
    }
    bool ok = program.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ok) program.hours = program.native_state().spec->session;
    if (ok && !live) program.run(bars.data(), static_cast<int>(bars.size()));
    if (live) {
        ok = ok && program.stream_begin(bars.data(), 1, spec.input_tf, spec.script_tf);
        for (std::size_t k = 1; k < bars.size(); ++k) ok = ok && program.stream_push_bar(bars[k]);
        ok = ok && program.stream_end(false);
    }
    expect(ok && program.native_state().kind == NativeLifecycleKind::Completed,
           row + ": the run stopped: " + program.last_error());
}

constexpr const char* one_grid[] = {"0930-1130,1300-1600", "0930-1130U1300-1600"};

// Half hours of a Monday and the first of Tuesday. Counted from 09:30 the
// hours open at 09:30 (closing at 1), 10:30 (3), 12:30, traded from 13:00 (4),
// 13:30 (6), 14:30 (8) and 15:30, cut at 16:00 (9); the four hours open at
// 09:30 (4) and 13:30 (9). An order sent on a bar's close pays the opening of
// the next bar, that of 13:30.
void the_bars_count_over_the_break() {
    const std::vector<int> inputs{570, 600, 630, 660, 780, 810, 840, 870, 900, 930, 1440 + 570};
    struct Row {
        const char* script;
        std::size_t buy_after;
        std::vector<double> closes, paid;
    };
    const Row rows[] = {{"60", 3, {1, 3, 4, 6, 8, 9}, {5}}, {"240", 1, {4, 9}, {5}}};
    for (const char* hours : one_grid) {
        for (const Row& row : rows) {
            for (const int way : {1, -1}) {
                for (const bool live : {false, true}) {
                    const auto name = std::string(hours) + ", bars of " + row.script
                        + (way > 0 ? ", long" : ", short") + (live ? ", stream" : ", batch");
                    Program program;
                    program.way = way;
                    program.buy_after = row.buy_after;
                    drive(name, program, settings(hours, "30", row.script), inputs, live);
                    same(name + ", closes", program.closes, row.closes);
                    same(name + ", paid", program.paid, row.paid);
                }
            }
        }
    }
}

// Hours that name no days are those of Monday to Friday, and run like the same
// hours with these days named: Friday trades, although its night closes on a
// Saturday, and Monday's opening is the next one.
//
// A night part and a day part, quarter hours of a Friday, bars of an hour. The
// night of 15:00 counts from 15:00 and not from 08:45. The settings show these
// hours as the program wrote them. Expectation corrected: hours without days were
// shown with ":23456", which names days that the program left open.
void a_night_and_a_day() {
    std::vector<int> inputs;
    std::vector<std::int64_t> opens;
    for (const auto& part : {std::pair(525, 825), std::pair(900, 1740)}) {
        for (int at = part.first; at < part.second; at += 15) inputs.push_back(at);
        for (int at = part.first; at < part.second; at += 60) opens.push_back(at);
    }
    for (const std::string hours : {"0845-1345,1500-0500", "0845-1345,1500-0500:23456"}) {
        Program program;
        program.date = friday;
        drive(hours, program, settings(hours, "15", "60"), inputs, false);
        same(hours + ", openings", program.opens, opens);
        expect(program.in_session, hours + ": a bar lies out of session");
        expect(program.hours == hours, hours + ": shown as " + program.hours);
    }
}

// A long night and a short day: more of the night lies behind midnight than
// before it, so both parts count from 19:00. Five minutes of input, bars of
// four hours: that of 07:00 holds both sides of the break and closes at 182.
void a_long_night_and_a_short_day() {
    std::vector<int> inputs;
    for (const auto& part : {std::pair(1140, 1905), std::pair(1950, 2240)})
        for (int at = part.first; at < part.second; at += 5) inputs.push_back(at);
    for (const std::string hours : {"1900-0745,0830-1320", "1900-0745,0830-1320:23456"}) {
        Program program;
        program.buy_after = 4;
        drive(hours, program, settings(hours, "5", "240"), inputs, false);
        same(hours + ", closes", program.closes, {47, 95, 143, 182, 210});
        same(hours + ", paid", program.paid, {183});
        expect(program.in_session, hours + ": a bar lies out of session");
    }
}

// Three windows, half hours of a Friday, of its night and of Monday from
// 09:00, bars of an hour. Counted from 09:00 the bar of 13:00 holds 13:30
// alone (5), and the night's last bar is cut at 02:30 (18). Without named days
// the settings show ",U", and the same hours can be written that way.
// Expectation corrected: they were shown with U alone and ":23456".
void three_windows_past_midnight() {
    std::vector<int> inputs;
    for (const auto& part : {std::pair(540, 690), std::pair(810, 900), std::pair(1260, 1590),
                             std::pair(3 * 1440 + 540, 3 * 1440 + 600)})
        for (int at = part.first; at < part.second; at += 30) inputs.push_back(at);
    for (const std::string hours : {"0900-1130,1330-1500,2100-0230", "0900-1130,U1330-1500,U2100-0230",
                                    "0900-1130,1330-1500,2100-0230:23456", "0900-1130U1330-1500U2100-0230:23456"}) {
        const std::string shown = hours.find(':') == hours.npos ? "0900-1130,U1330-1500,U2100-0230"
                                                                : "0900-1130U1330-1500U2100-0230:23456";
        for (const bool live : {false, true}) {
            const auto name = hours + (live ? ", stream" : ", batch");
            Program program;
            program.date = friday;
            drive(name, program, settings(hours, "30", "60"), inputs, live);
            same(name + ", closes", program.closes, {1, 3, 4, 5, 7, 9, 11, 13, 15, 17, 18, 20});
            expect(program.in_session, name + ": a bar lies out of session");
            expect(program.hours == shown, name + ": shown as " + program.hours);
        }
    }
}

// The break cuts the series bar of 11:00, which would run to 12:30 or, at a
// period that half hours do not divide, to 11:45. It comes with the input of
// 11:00 and does not wait for that of 13:00.
void a_series_bar_that_the_break_cuts() {
    const std::vector<int> inputs{570, 600, 630, 660, 780};
    struct Row {
        const char* tf;
        bool supplied;  // the exchange's own bar of 11:00, which such a period needs
        std::vector<std::int64_t> series;
    };
    const Row rows[] = {{"90", false, {570, 630, 660, 660}},
                        {"45", true, {570, 600, 615, 630, 660, 660}}};
    for (const char* hours : one_grid) {
        for (const Row& row : rows) {
            for (const bool live : {false, true}) {
                const auto name = std::string(hours) + ", series of " + row.tf
                    + (live ? ", stream" : ", batch");
                auto spec = settings(hours, "30", "30");
                NativeTimeframeSubscription series;
                series.tf = row.tf;
                if (row.supplied)
                    series.authoritative_bars = {{100, 100, 100, 100, 1, monday + 660 * minute}};
                spec.subscriptions.push_back(series);
                Program program;
                drive(name, program, spec, inputs, live);
                same(name, program.series, row.series);
                expect(program.confirmed, name + ": a bar waited for a later input");
            }
        }
    }
}

// The bar of 09:00 goes on behind the break, but nothing trades from the
// reopening at 12:30 to the bar's end at 13:00. The data has the next input
// behind that end, so the bar comes with its own last input, that of 11:15, also
// where the exchange's own bars are supplied.
void a_break_with_no_input_behind_it() {
    std::vector<int> inputs;
    for (int at = 540; at < 690; at += 15) inputs.push_back(at);
    inputs.push_back(780);
    for (const std::string hours : {"0900-1130,1230-1530", "0900-1130U1230-1530"}) {
        for (const bool supplied : {false, true}) {
            const auto name = hours + (supplied ? ", supplied bars of 240" : ", series of 240");
            auto spec = settings(hours, "15", supplied ? "45" : "15");
            NativeTimeframeSubscription series;
            series.tf = "240";
            if (supplied) series.authoritative_bars = {{100, 100, 100, 100, 1, monday + 540 * minute}};
            spec.subscriptions.push_back(series);
            Program program;
            drive(name, program, spec, inputs, false);
            same(name, program.series, {540, 675});
            expect(program.confirmed, name + ": the bar waited for a later input");
        }
    }
}

// The days leave out Sunday's evening and Saturday's morning. The night before
// Monday can stand in the data all the same, and Friday's night ends at a break
// with no opening behind it. Quarter hours of such a night, then Monday's
// 08:30: every bar of an hour comes with its own last input, and so does the
// last one, which the break cuts at 07:45. A stream refuses Sunday's night.
void a_night_beside_a_weekend() {
    struct Night {
        const char* name;
        int from;
        bool live;
    };
    for (const std::string hours : {"1900-0745,0830-1320:23456", "1900-0745U0830-1320:23456"}) {
        for (const Night& night : {Night{", Sunday's night", -300, false},
                                   Night{", Friday's night", -3180, false},
                                   Night{", Friday's night, stream", -3180, true}}) {
            const auto name = hours + night.name;
            std::vector<int> inputs;
            for (int at = 0; at <= 750; at += 15) inputs.push_back(night.from + at);
            inputs.push_back(510);
            std::vector<std::int64_t> bars;
            for (int at = 0; at <= 750; at += 60) {
                bars.push_back(night.from + at);
                bars.push_back(night.from + std::min(at + 45, 750));
            }
            auto spec = settings(hours, "15", "15");
            NativeTimeframeSubscription hour;
            hour.tf = "60";
            spec.subscriptions.push_back(hour);
            Program program;
            drive(name, program, spec, inputs, night.live);
            same(name, program.series, bars);
            expect(program.confirmed, name + ": a bar waited for a later input");
        }
    }
}

// Friday's night closes on a Saturday, and no day part follows it. The bar of
// 07:00 goes on behind the break on other days; on this one it ends at 07:45
// and comes with its last input, whether the day part closes behind the bar's
// end (13:20) or in front of it (10:30). Quarter hours of the night, then
// Monday's 08:30, bars of four hours.
void a_night_without_its_day_part() {
    std::vector<int> inputs;
    for (int at = -3180; at <= -2430; at += 15) inputs.push_back(at);
    inputs.push_back(510);
    for (const std::string hours : {"1900-0745U0830-1320:23456", "1900-0745U0830-1030:23456"}) {
        for (const bool live : {false, true}) {
            const auto name = hours + ", Friday's night, series of 240" + (live ? ", stream" : ", batch");
            auto spec = settings(hours, "15", "15");
            NativeTimeframeSubscription series;
            series.tf = "240";
            spec.subscriptions.push_back(series);
            Program program;
            drive(name, program, spec, inputs, live);
            same(name, program.series, {-3180, -2955, -2940, -2715, -2700, -2475, -2460, -2430});
            expect(program.confirmed, name + ": a bar waited for a later input");
        }
    }
}

// The exchange's own bars of Sunday's night, at a period that half hours do
// not divide, in a run that begins on Friday at 12:30. No bar comes before the
// data has passed its end: that of 19:00, which ends at 19:45, comes with the
// input of 20:00, and that of 19:45 with the one of 20:30.
void supplied_bars_of_a_night_that_the_days_leave_out() {
    const std::vector<int> inputs{-3570, -300, -270, -240, -210, 510};
    auto spec = settings("1900-0745,0830-1320:23456", "30", "30");
    NativeTimeframeSubscription series;
    series.tf = "45";
    series.authoritative_bars = {{100, 100, 100, 100, 1, monday - 300 * minute},
                                 {100, 100, 100, 100, 1, monday - 255 * minute}};
    spec.subscriptions.push_back(series);
    Program program;
    const std::string name = spec.session + ", the exchange's own bars of 45 on Sunday's night";
    drive(name, program, spec, inputs, false);
    same(name, program.series, {-3585, -3570, -300, -240, -255, -210});
}

}  // namespace

int main() {
    the_bars_count_over_the_break();
    a_night_and_a_day();
    a_long_night_and_a_short_day();
    three_windows_past_midnight();
    a_series_bar_that_the_break_cuts();
    a_break_with_no_input_behind_it();
    a_night_beside_a_weekend();
    a_night_without_its_day_part();
    supplied_bars_of_a_night_that_the_days_leave_out();
    if (!failures) std::printf("test_native_hours_with_a_break: ok\n");
    return failures ? 1 : 0;
}
