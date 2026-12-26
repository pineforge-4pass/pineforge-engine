#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

// A live run is told with closing_prints at which closes its feed sends a print. "If one doesn't come there, the run
// names the first such close" in the warning `closing_print_missing` (docs/pages/report-schema.md): with the next bar
// or trade, or with a time behind the close. A run whose prints all come never has it. The trade of a closing auction
// can come some seconds late, a longer bar can hold the print, and what the history lacks is not the feed's.
// The rows are of 15 minutes, and the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Day 0 is Monday, 5 February 2035. All times are in UTC, in minutes from midnight.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2035, 2, 5) + day) * 1440 + minutes) * 60'000;
}

struct Part {
    int opens, closes;
};
struct Feed {
    std::string hours = "0930-1600";
    std::vector<Part> parts{{570, 960}};  // when each day trades
    int told = 1;                         // the run's closing_prints
    int width = 15;                       // of the feed's bars and of the chart's, in minutes
    std::set<std::pair<int, std::size_t>> without;  // the day and the part at whose end no print comes
    bool trades = false;
    bool time_behind = false;             // the feed ends on Tuesday and tells the time from there on
};

struct Script final : source::PineStrategyHost {
    explicit Script(const Feed& feed) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(feed.hours);
        set_syminfo_metadata("closing_prints", feed.told);
    }
    // The closes that the run has named.
    std::string named() {
        std::string out;
        const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(this)));
        for (const auto& warning : told.items) {
            if (warning.at("code").text() != "closing_print_missing") continue;
            const auto& args = warning.at("args");
            out += args.at("first_day").text() + ' ' + args.at("first_time").text() + ';';
            // On hours with a break pineforge-live takes the word last and no 1 (runner/README.md, "Warmup and feeds").
            for (const char* way : {"hand it in", "1 (in pineforge-live the word last)"})
                if (args.at("hint").text().find(way) == std::string::npos) out += " without a way out;";
        }
        return out;
    }

private:
    void on_source_bar(const Bar&) override {}
};

Bar flat_at(Stamp time) {
    const double price = 100.0 + static_cast<double>(time / 900'000 % 7);
    return {price, price, price, price, 1, time};
}

struct Input {
    Stamp time;
    bool print;
};
// Monday is the history, and it has no prints. Tuesday, Wednesday, Thursday and Friday's first bar come live.
std::vector<Input> inputs_of(const Feed& feed, int day) {
    std::vector<Input> inputs;
    for (std::size_t i = 0; i < feed.parts.size(); ++i) {
        for (int time = feed.parts[i].opens; time < feed.parts[i].closes; time += feed.width) {
            inputs.push_back({at(day, time), false});
            if (day == 4) return inputs;
        }
        const bool sent = i + 1 == feed.parts.size() || feed.told == 2;
        if (day > 0 && sent && !feed.without.count({day, i})) inputs.push_back({at(day, feed.parts[i].closes), true});
    }
    return inputs;
}

std::string played(const Feed& feed) {
    Script script(feed);
    std::vector<Bar> known;
    for (const Input& input : inputs_of(feed, 0)) known.push_back(flat_at(input.time));
    const auto width = std::to_string(feed.width);
    if (!script.stream_begin(known.data(), static_cast<int>(known.size()), width, width))
        return "the run doesn't begin: " + script.last_error();
    std::uint64_t number = 0;
    for (int day = 1; day <= (feed.time_behind ? 1 : 4); ++day)
        for (const Input& input : inputs_of(feed, day)) {
            const Bar bar = flat_at(input.time);
            const auto later = input.print ? 31'000 : 420'000;
            const bool goes = feed.trades ? script.stream_push_tick({input.time + later, ++number, bar.close, 1})
                                          : script.stream_push_bar(bar);
            if (!goes) return "the run stops: " + script.last_error();
        }
    if (feed.time_behind) {
        // At the close itself the print can still come.
        const Stamp close = at(1, feed.parts.back().closes);
        if (!script.stream_advance_time(close) || !script.named().empty()) return "named at the close itself";
        if (!script.stream_advance_time(close + 1)) return "the run stops: " + script.last_error();
    }
    return script.named();
}
}  // namespace

int main() {
    const auto with_a_break = [](Feed& feed) {
        feed.hours = "0930-1200,1300-1600";
        feed.parts = {{570, 720}, {780, 960}};
    };
    const struct {
        const char* what;
        std::function<void(Feed&)> change;
        std::string expected;
    } cases[]{
        {"every print comes", [](Feed&) {}, ""},
        {"no print ever comes", [](Feed& feed) { feed.without = {{1, 0}, {2, 0}, {3, 0}}; }, "2035-02-06 16:00;"},
        {"one day has none", [](Feed& feed) { feed.without = {{2, 0}}; }, "2035-02-07 16:00;"},
        {"trades, each print half a minute late", [](Feed& feed) { feed.trades = true; }, ""},
        {"trades, one day has none", [](Feed& feed) {
            feed.trades = true;
            feed.without = {{2, 0}};
        }, "2035-02-07 16:00;"},
        {"a time behind the close", [](Feed& feed) {
            feed.without = {{1, 0}};
            feed.time_behind = true;
        }, "2035-02-06 16:00;"},
        {"told of the day's last close, none at noon", with_a_break, ""},
        {"told of the breaks, too, none at noon on one day", [&](Feed& feed) {
            with_a_break(feed);
            feed.told = 2;
            feed.without = {{2, 0}};
        }, "2035-02-07 12:00;"},
        // The last bar of a day is the one of 15:30, and the close lies in it.
        {"bars of an hour", [](Feed& feed) {
            feed.width = 60;
            feed.without = {{1, 0}, {2, 0}, {3, 0}};
        }, ""},
        // The morning's last bar is the one of 11:30, and noon lies in it.
        {"bars of an hour, told of the breaks, too", [&](Feed& feed) {
            with_a_break(feed);
            feed.told = 2;
            feed.width = 60;
            feed.without = {{1, 0}, {2, 0}, {3, 0}};
        }, ""},
    };
    int wrong = 0;
    for (const auto& one : cases) {
        Feed feed;
        one.change(feed);
        const auto got = played(feed);
        if (got == one.expected) continue;
        ++wrong;
        std::cerr << "FAIL [" << one.what << "]: got \"" << got << "\", expected \"" << one.expected << "\"\n";
    }
    return wrong != 0;
}
