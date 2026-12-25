#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

// The hours of a single date say which bars may stay away on it. A bar that comes beside
// them, where the usual hours trade, is taken: behind an early close, before a late opening
// and in a break. A live run then tells the chart bars of the run over all bars, each input
// in one of them. Only a chart bar that these hours cut short has ended at the cut, and what
// would still lie in it is in none. A bar of the date's own hours that stays away is still a
// gap, and no bar comes twice. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute;
constexpr char usual[] = "0930-1600:23456";

// January 2001 in UTC: the 8th is a Monday.
constexpr Stamp at(int date, int hhmm) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Row {
    const char* name;
    const char* own;                        // the hours of Tuesday the 9th
    std::vector<std::pair<int, int>> held;  // the first and the last bar of each stretch on Tuesday
    const char* refused = nullptr;          // what a live script says to Tuesday's last bar
    const char* refused_by_program = refused;
    bool cut = false;                       // these hours cut the hour short that holds the second stretch
};

const std::vector<Row> rows{
    {"behind an early close", "0930-1300", {{930, 1245}, {1300, 1315}, {1400, 1415}}, nullptr, nullptr, true},
    {"before a late opening", "1100-1600", {{1000, 1015}, {1100, 1545}}},
    {"in a break", "0930-1100,1200-1600", {{930, 1045}, {1115, 1115}, {1200, 1545}}, nullptr, nullptr, true},
    {"bars of the own hours missing", "0930-1300", {{930, 1200}, {1400, 1400}}, "the first missing bar opens at"},
    // expectation corrected: the program's refusal said "duplicate" -> "a bar with this time has come already", because
    // it names the time now and says what is wrong with it, as the script's does (CHANGELOG.md, "a second bar").
    {"a late bar twice", "0930-1300", {{930, 1245}, {1400, 1400}, {1400, 1400}}, "out of order",
     "a bar with this time has come already"},
};

// The time, the first and the last price and the volume of every chart bar.
using Table = std::vector<std::vector<double>>;

class Script final : public source::PineStrategyHost {
public:
    Table bars;

    Script(const Row& row, const char*) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(usual);
        add_session_correction(20010109, row.own);
    }

private:
    void on_source_bar(const Bar& bar) override {
        bars.push_back({static_cast<double>(bar.timestamp), bar.open, bar.close, bar.volume});
    }
};

class Native final : public NativeStrategyHost {
public:
    Table bars;

    Native(const Row& row, const char* chart) {
        NativeRunSpec spec;
        spec.identity = {"bars-beside-own-hours", 1};
        spec.input_tf = "15";
        spec.script_tf = chart;
        spec.tickerid = "TEST:OWN";
        spec.type = "stock";
        spec.currency = spec.basecurrency = "USD";
        spec.timezone = "UTC";
        spec.session = usual;
        spec.session_corrections.emplace_back(20010109, row.own);
        spec.initial_capital = 10'000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        configure_native(spec);  // a refusal shows in the run's error
    }

private:
    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        bars.push_back({static_cast<double>(bar.timestamp), bar.open, bar.close, bar.volume});
    }
};

// The numbers of the first bar and of the one behind the last that would still lie in a chart bar
// which has ended. Zero twice: there is none.
using Ended = std::pair<std::size_t, std::size_t>;

template <class Host>
bool check(const char* program, const Row& row, const char* refused, const char* chart,
           const std::vector<Bar>& tape, std::size_t tuesday, std::size_t last, const Ended& ended) {
    const auto where = std::string(row.name) + ", " + program + ", a chart of " + chart + " minutes";
    const auto fail = [&](const std::string& expected, const Host& host, const std::string& got) {
        std::cerr << "FAIL " << where << ": expected " << expected << ", got " << got << ", '" << host.last_error()
                  << "'\n";
        return false;
    };

    Host whole(row, chart);
    if (!refused) {
        whole.run(tape.data(), static_cast<int>(tape.size()), "15", chart);
        double inputs = 0;
        std::set<double> times;
        for (const auto& bar : whole.bars) {
            times.insert(bar.front());
            inputs += bar.back();
        }
        if (!whole.last_error().empty() || inputs != static_cast<double>(tape.size())
            || times.size() != whole.bars.size())
            return fail("every one of " + std::to_string(tape.size()) + " bars in one chart bar", whole,
                        std::to_string(inputs) + " in " + std::to_string(whole.bars.size()) + " chart bars at "
                            + std::to_string(times.size()) + " times");
    }

    // A live run can begin with any of Tuesday's bars. The ones before it are its history.
    for (auto known = tuesday; known <= last; ++known) {
        Host live(row, chart);
        auto taken = live.stream_begin(tape.data(), static_cast<int>(known), "15", chart) ? known : 0;
        while (taken && taken < tape.size() && live.stream_push_bar(tape[taken])) ++taken;
        const auto from = "live from bar " + std::to_string(known);
        if (refused) {
            if (taken == last && live.last_error().find(refused) != std::string::npos) continue;
            return fail(from + " to refuse bar " + std::to_string(last) + " with '" + refused + "'", live,
                        std::to_string(taken) + " bars");
        }
        if (taken != tape.size() || !live.stream_end(false))
            return fail(from + " to take all " + std::to_string(tape.size()) + " bars", live, std::to_string(taken));
        // expectation corrected: the bars behind the cut refused -> taken, and in no chart bar, because
        // "what still comes for an ended bar is in none of the chart" and beside a date's own hours "a
        // confirmed bar is taken as well, so that no such day ends the run" (docs/pages/native-engine.md,
        // "The end of a chart's bar in a live run"). A bar of the history can still lie behind the cut.
        auto told = whole.bars;
        if (known < ended.second) {
            const auto missing = static_cast<double>(ended.second - std::max(known, ended.first));
            for (auto& bar : told) {
                if (bar[2] != static_cast<double>(ended.second)) continue;  // it doesn't close with the last of them
                bar[2] -= missing;
                bar[3] -= missing;
            }
        }
        if (live.bars == told) continue;
        return fail(from + " to tell the chart bars of the run over all bars, without what came for an ended one",
                    live, std::to_string(live.bars.size()) + " beside " + std::to_string(told.size()));
    }
    return true;
}

bool check(const Row& row) {
    std::vector<Bar> tape;
    const auto add = [&](int date, int first, int last) {
        for (auto time = at(date, first); time <= at(date, last); time += step) {
            // A flat bar of volume 1. Its price is its number, from 1 on.
            const auto price = static_cast<double>(tape.size() + 1);
            tape.push_back({price, price, price, price, 1, time});
        }
    };
    add(8, 930, 1545);
    const auto tuesday = tape.size();
    std::vector<std::size_t> behind;  // the number of the bar behind each stretch
    for (const auto& [first, last] : row.held) {
        add(9, first, last);
        behind.push_back(tape.size());
    }
    const auto last = tape.size() - 1;
    add(10, 930, 1545);

    bool ok = true;
    for (const std::string chart : {"15", "30", "60"}) {
        const auto ended = row.cut && chart == "60" ? Ended{behind[0], behind[1]} : Ended{};
        ok &= check<Script>("a script", row, row.refused, chart.c_str(), tape, tuesday, last, ended);
        ok &= check<Native>("a C++ program", row, row.refused_by_program, chart.c_str(), tape, tuesday, last, ended);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
