#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A script whose run lists trading days and a program with the same list whose series lie
// on the grid of a chart and wait for their close (series_on_chart_grid and
// series_wait_for_close) read the same requested bars and get the same warnings. Only a
// script's run looks at the dates in front of the data, though (Case::lacks_three_days).
//
// docs/pages/native-engine.md says which bars ("Authoritative bars" and "Bars on the grid
// of a chart"): a day that the list names ends at its listed close, every other one at the
// usual close. The chart's bar that reaches the close ends the requested bar, also when the
// last inputs of that chart bar are missing. Where the chart's bars stop before the close,
// the requested bar comes with the first bar of the next session. Without a list the types
// forex, cfd and crypto wait in the same way, and so does every type in hours that leave no
// close between two days. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000;

// January 2030: the 14th is a Monday.
constexpr Stamp at(int date, int clock) {
    return 1'893'456'000'000 + ((date - 1) * 1440 + clock / 100 * 60 + clock % 100) * minute;
}

// Inputs without a gap from one time of a date to another.
struct Stretch {
    int date, from, until;
};

// What each bar of the chart reads of a period: the last chart bar in its latest complete
// bar, counted from 1. 0: there is none yet.
struct Reads {
    const char* period;
    std::vector<int> last;
};

struct Case {
    const char* name;
    const char* hours;
    int input, chart;  // how long an input and a bar of the chart last, in minutes
    std::vector<Stretch> trades;
    std::vector<int> off;                          // the list: days off
    std::vector<std::pair<int, const char*>> own;  // and days with hours of their own
    std::vector<Reads> reads;
    std::string warnings;
    std::vector<Stamp> openings{};  // of the first period's bars, where the caller hands them in
    // The week that the chart begins in is shown, and its Monday to Wednesday have no bars.
    bool lacks_three_days = false;
};

// The run's word on a request whose bars had to wait: on how many days, and the first one.
std::string late(int days, int first, const char* period, int site) {
    return "{\"args\":{\"days\":" + std::to_string(days) + ",\"first_day\":\"2030-01-" + std::to_string(first)
        + "\",\"requested_tf\":\"" + period + "\",\"sec_id\":" + std::to_string(site)
        + "},\"code\":\"request_ended_next_day\"}";
}

// The price of an input is the number of its chart bar.
std::vector<Bar> inputs_of(const Case& c) {
    std::vector<Bar> inputs;
    int number = 0;
    for (const auto& part : c.trades) {
        const Stamp first = at(part.date, part.from);
        for (Stamp open = first; open < at(part.date, part.until); open += c.input * minute) {
            if ((open - first) % (c.chart * minute) == 0) ++number;
            const double price = number;
            inputs.push_back({price, price, price, price, 1, open});
        }
    }
    return inputs;
}

// The bars that the caller hands in for the first period. Each has the price of its last input.
std::vector<Bar> bars_handed_in(const Case& c) {
    std::vector<Bar> bars;
    for (Bar input : inputs_of(c)) {
        if (bars.size() < c.openings.size() && c.openings[bars.size()] <= input.timestamp)
            bars.push_back(input);
        if (bars.empty()) continue;
        input.timestamp = c.openings[bars.size() - 1];
        bars.back() = input;
    }
    return bars;
}

// The latest complete bar of each period, as one bar of the chart reads it.
using Row = std::vector<Bar>;

class Script final : public source::PineStrategyHost {
public:
    std::vector<Row> rows;

    explicit Script(const Case& c) : case_(c), now_(c.reads.size()) {}

private:
    const Case& case_;
    Row now_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int site = 0;
        for (const auto& asked : case_.reads)
            register_security_eval(site++, asked.period, input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) now_.at(static_cast<std::size_t>(site)) = bar;
    }
    void on_source_bar(const Bar&) override { rows.push_back(now_); }
};

class Program final : public NativeStrategyHost {
public:
    std::vector<Row> rows;

    explicit Program(const Case& c) : series_(c.reads.size()) {}

private:
    const std::size_t series_;

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        Row now(series_);
        for (std::size_t i = 0; i < series_; ++i)
            if (const auto bar = native_series_bar(i)) now[i] = *bar;
        rows.push_back(now);
    }
};

template <class Host>
bool check(Host& host, const char* who, const char* type, const Case& c, bool ready) {
    const auto inputs = inputs_of(c);
    if (ready)
        host.run(inputs.data(), static_cast<int>(inputs.size()), std::to_string(c.input), std::to_string(c.chart));
    const std::string name = std::string(who) + ", " + type + ", " + c.name + ": ";
    const auto bars = c.reads.front().last.size();
    if (!ready || host.last_run_status() != 0 || !host.last_error().empty() || host.rows.size() != bars) {
        std::cerr << "NOT COMPARED " << name << "expected " << bars << " bars and no error, got "
                  << (ready ? "" : "a refusal, ") << host.rows.size() << " bars and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < c.reads.size(); ++i)
        for (std::size_t bar = 0; bar < bars; ++bar) {
            const int want = c.reads[i].last[bar], got = static_cast<int>(host.rows[bar][i].close);
            if (got == want) continue;
            std::cerr << "FAIL " << name << c.reads[i].period << " on bar " << bar + 1 << ": expected the one up to bar "
                      << want << ", got " << got << '\n';
            ok = false;
        }
    const char* const text = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    std::string warnings = text ? text : "no text";
    // expectation corrected: [] -> one warning of a script, because it is told now that the first week is shown without
    // days that the hours name
    if (c.lacks_three_days && std::string(who) == "a script") {
        const std::string begins = "{\"args\":{\"days\":3,\"first_day\":\"2030-01-14\",\"hint\":\"",
                          ends = "\"},\"code\":\"untold_days_without_bars\"}";
        const auto from = warnings.find(begins), to = warnings.find(ends, from);
        if (from == std::string::npos || to == std::string::npos) {
            std::cerr << "FAIL " << name << "expected a warning of the three days, got " << warnings << '\n';
            return false;
        }
        warnings.erase(from, to + ends.size() - from);
    }
    if (warnings != c.warnings) {
        std::cerr << "FAIL " << name << "expected the warnings " << c.warnings << ", got " << warnings << '\n';
        ok = false;
    }
    return ok;
}

auto values(const Bar& bar) {
    return std::make_tuple(bar.timestamp, bar.open, bar.high, bar.low, bar.close, bar.volume);
}

// With the list, or without one for a type that waits by itself or in hours in which each one does.
bool same(const Case& c, const char* type, bool listed) {
    Script script(c);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(c.hours);
    script.set_syminfo_type(type);
    // The program names these, too; a script that isn't told them warns about its defaults.
    script.set_syminfo_mintick(0.01);
    script.set_syminfo_pointvalue(1);
    script.set_syminfo_string("currency", "USD");
    // The week that the chart begins in counts, too.
    script.set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(0, 0)));
    NativeRunSpec spec;
    spec.identity = {"waiting-series", 1};
    spec.input_tf = std::to_string(c.input);
    spec.script_tf = std::to_string(c.chart);
    spec.ticker = "MADE";
    spec.tickerid = "TEST:MADE";
    spec.type = type;
    spec.currency = spec.basecurrency = "USD";
    spec.timezone = "UTC";
    spec.session = c.hours;
    spec.initial_capital = 10'000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.series_on_chart_grid = true;
    for (const auto& asked : c.reads) spec.subscriptions.emplace_back().tf = asked.period;
    const auto bars = bars_handed_in(c);
    spec.subscriptions.front().authoritative_bars = bars;

    bool told = bars.empty() || script.set_native_security_feed(c.reads.front().period, bars.data(),
                                                                static_cast<int>(bars.size()));
    if (listed) {
        spec.series_wait_for_close = true;
        for (const int date : c.off) {
            told &= script.add_session_holiday(date);
            spec.session_holidays.push_back(date);
        }
        for (const auto& [date, hours] : c.own) {
            told &= script.add_session_correction(date, hours);
            spec.session_corrections.emplace_back(date, hours);
        }
    }
    Program program(c);
    const char* const kind = listed ? "with the list" : "without a list";
    bool ok = check(script, "a script", kind, c, told);
    ok &= check(program, "a program", kind, c, program.configure_native(spec).status == NativeSetupStatus::Applied);
    for (std::size_t bar = 0; bar < script.rows.size() && bar < program.rows.size(); ++bar)
        for (std::size_t i = 0; i < c.reads.size(); ++i)
            if (values(script.rows[bar][i]) != values(program.rows[bar][i])) {
                std::cerr << "FAIL " << kind << ", " << c.name << ": " << c.reads[i].period << " on bar " << bar + 1
                          << " differs between the script and the program\n";
                ok = false;
            }
    return ok;
}
}  // namespace

int main() {
    constexpr const char* day = "0900-1600:23456";
    constexpr const char* night = "1500-0500,0845-1350:23456";
    const std::vector<Case> cases{
        // Tuesday the 15th and Friday the 18th stop early. So does Wednesday, and the list says
        // so. Thursday is off. The days end with the bars 7, 12, 17 and 19.
        {"days that stop before their close", day, 60, 60,
         {{14, 900, 1600}, {15, 900, 1400}, {16, 900, 1400}, {18, 900, 1100}, {21, 900, 1200}},
         {20300117}, {{20300116, "0900-1400"}},
         {{"240", {0, 0, 0, 4, 4, 4, 7, 7, 7, 7, 11, 11, 12, 12, 12, 16, 17, 17, 17, 19, 19, 19}},
          {"D", {0, 0, 0, 0, 0, 0, 7, 7, 7, 7, 7, 7, 12, 12, 12, 12, 17, 17, 17, 19, 19, 19}},
          {"W", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 19, 19, 19}}},
         "[" + late(2, 15, "240", 0) + "," + late(2, 15, "D", 1) + "," + late(1, 18, "W", 2) + "]"},
        // Tuesday's last input is the one of 15:15, and its chart bar reaches 16:00. Wednesday's
        // is the one of 13:15, whose chart bar ends at 14:00. The days end with 7, 14 and 19.
        {"chart bars without their last inputs", day, 15, 60,
         {{14, 900, 1600}, {15, 900, 1530}, {16, 900, 1330}, {17, 900, 1200}}, {20300121}, {},
         {{"240", {0, 0, 0, 4, 4, 4, 7, 7, 7, 7, 11, 11, 11, 14, 14, 14, 14, 18, 18, 19, 19, 19}},
          {"D", {0, 0, 0, 0, 0, 0, 7, 7, 7, 7, 7, 7, 7, 14, 14, 14, 14, 14, 14, 19, 19, 19}}},
         "[" + late(1, 16, "240", 0) + "," + late(1, 16, "D", 1) + "]"},
        // The bar of 13:30 is a day's last whole one: five minutes are left behind it. Thursday
        // ends with bar 3, and Friday with its week on bar 6.
        {"a night apart", night, 15, 15,
         {{16, 1500, 1515}, {17, 1315, 1345}, {17, 1500, 1515}, {18, 1315, 1345}, {18, 1500, 1515}, {21, 845, 900}},
         {20300201}, {}, {{"D", {0, 0, 3, 3, 3, 6, 6, 6}}, {"W", {0, 0, 0, 0, 0, 6, 6, 6}}}, "[]", {}, true},
        // It is the chart's bar that counts: one of five minutes would still fit.
        {"a night apart, from five minutes", night, 5, 15,
         {{16, 1500, 1515}, {17, 1315, 1345}, {17, 1500, 1515}, {18, 1315, 1345}, {18, 1500, 1515}, {21, 845, 900}},
         {20300201}, {}, {{"D", {0, 0, 3, 3, 3, 6, 6, 6}}, {"W", {0, 0, 0, 0, 0, 6, 6, 6}}}, "[]", {}, true},
        // The two rules hold for bars that the caller hands in, too, here of a period that is no
        // multiple of the chart's. That of 13:25 is a day's last one and ends with bar 3 and bar 6.
        {"a night apart, 40 minutes handed in", night, 5, 15,
         {{16, 1500, 1515}, {17, 1315, 1345}, {17, 1500, 1515}, {18, 1315, 1345}, {18, 1500, 1515}, {21, 845, 900}},
         {20300201}, {}, {{"40", {0, 2, 3, 3, 5, 6, 6, 7}}}, "[]",
         {at(16, 1500), at(17, 1245), at(17, 1325), at(17, 1500), at(18, 1245), at(18, 1325), at(18, 1500), at(21, 845)}},
        // Tuesday's bar of 15:00 ends with bar 14, whose last inputs are missing. Wednesday stops
        // at 10:00, and its bar would close at 10:30: it comes with bar 16, and the run says so.
        {"chart bars without their last inputs, 90 minutes handed in", day, 15, 60,
         {{14, 900, 1600}, {15, 900, 1530}, {16, 900, 1000}, {17, 900, 1000}}, {20300121}, {},
         {{"90", {0, 2, 3, 3, 5, 6, 7, 7, 9, 10, 10, 12, 13, 14, 14, 15}}}, "[" + late(1, 16, "90", 0) + "]",
         {at(14, 900), at(14, 1030), at(14, 1200), at(14, 1330), at(14, 1500), at(15, 900),
          at(15, 1030), at(15, 1200), at(15, 1330), at(15, 1500), at(16, 900), at(17, 900)}},
    };
    bool ok = true;
    for (const auto& c : cases) {
        ok &= same(c, "stock", true);
        // Only the first list says something about the days that the chart has.
        if (c.own.empty()) ok &= same(c, "forex", false);
    }
    // Monday ends at 17:00, but its bars stop at 20:00 on Sunday, and Wednesday's at 22:00 on Tuesday.
    // Tuesday has a bar in the evening and two up to its end. The days end with the bars 3, 6 and 11.
    const Case no_close{"no close between two days", "1700-1700:23456", 60, 60,
                        {{13, 1700, 2000}, {14, 1700, 1800}, {15, 1500, 2200}, {16, 1700, 1800}}, {}, {},
                        {{"240", {0, 0, 0, 3, 4, 6, 6, 6, 6, 10, 10, 11}},
                         {"D", {0, 0, 0, 3, 3, 6, 6, 6, 6, 6, 6, 11}}},
                        "[" + late(2, 14, "240", 0) + "," + late(2, 14, "D", 1) + "]"};
    for (const char* type : {"bond", "forex"}) ok &= same(no_close, type, false);
    return ok ? 0 : 1;
}
