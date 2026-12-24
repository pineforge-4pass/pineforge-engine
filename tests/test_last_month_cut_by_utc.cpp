#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's file can cut its months at one time by UTC all the year, as at 22:00. In New York's winter that is
// 17:00, where the hours 1700-1700 open a day, and a file that ends with March can have stamps of a winter alone. So no
// stamp shows the cut. But the clocks have changed in March: by the hours it ends on its last day at 21:00 by UTC, and
// on file it goes on for one more hour. Its close tells it, the price of the last row ahead of the cut, or one a price
// step beside it if the file is another seller's.
//
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). So
// no chart bar shows the close of March before that hour is over, and the first one that ends with it or behind it
// does. In a file that goes by New York's own clock the month is over at 17:00 there, an hour sooner. So it is where
// each month closes at a settlement price, even if that is the very price of an hour later: February's doesn't close
// with its last row then, either. That goes for a request in the script's text as for one that the script makes while
// it runs, on a chart of the rows and on one of days.
//
// The dates and the prices are made up. The rows count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2031, month, date) * day; }
constexpr Stamp clocks_change = on(3, 9) + 7 * hour;  // on a Sunday, at 2:00 in New York
Stamp in_new_york(Stamp ms) { return ms - (ms < clocks_change ? 5 : 4) * hour; }

// From Sunday to Friday, 17:00 in New York.
bool trades(Stamp ms) {
    const Stamp date = in_new_york(ms) / day, clock = in_new_york(ms) % day;
    const int weekday = static_cast<int>((date + 3) % 7);  // Monday is 0
    return weekday < 4 || (weekday == 4 && clock < 17 * hour) || (weekday == 6 && clock >= 17 * hour);
}
// The next 17:00 in New York.
Stamp day_ends(Stamp ms) { return ms + day - (in_new_york(ms) + 7 * hour) % day; }

struct File {
    const char* name;
    bool by_utc;     // its months are cut at 22:00 by UTC, else at 17:00 in New York
    double beside;   // how far each closes from its last row, for a seller of its own
    double settles;  // and from it to the price of an hour later, as a share of that way
};
constexpr File files[]{{"cut at 22:00 by UTC", true, 0, 0},
                       {"cut at 22:00 by UTC, another seller's", true, 0.01, 0},
                       {"cut at 17:00 in New York", false, 0, 0},
                       {"cut at 17:00 in New York, another seller's", false, 0.01, 0},
                       {"cut at 17:00 in New York and closed at a settlement price", false, 0, 1}};

struct Chart {
    int minutes;   // of each row
    bool of_days;  // else each row is a chart bar
};
constexpr Chart charts[]{{30, false}, {60, false}, {60, true}};

// Made in the script's text, and then while it runs.
using Looks = std::array<double, 2>;

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double price = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) price = bar.close; }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script() {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("1700-1700");
        set_syminfo_type("forex");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_[0] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "1M", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("1M", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        now_[1] = dynamic_cast<const Made&>(service.published(handle)).price;
        looks.push_back(now_);
    }

    Looks now_{};
};

bool check(const Chart& chart, const File& months) {
    const Stamp width = chart.minutes * minute, march = on(3, 2) + 22 * hour;
    const Stamp march_ends = on(3, 31) + (months.by_utc ? 22 : 21) * hour;
    std::vector<Bar> rows, file;
    std::vector<Stamp> ends;  // of each chart bar
    double number = 0;
    for (Stamp at = on(2, 23) + 22 * hour; at < on(4, 4) + 21 * hour; at += width) {
        if (!trades(at)) continue;
        ++number;
        rows.push_back({number, number, number, number, 1, at});
        const Stamp end = chart.of_days ? day_ends(at) : at + width;
        if (ends.empty() || ends.back() != end) ends.push_back(end);
        if (at >= march_ends) continue;
        if (file.empty() || (file.size() == 1 && at >= march)) file.push_back({number, number, number, number, 0, at});
        Bar& bar = file.back();
        bar.high = bar.close = number + months.beside + months.settles * 60 / chart.minutes;
        bar.volume += 1;
    }
    const auto first = static_cast<std::size_t>(
        std::lower_bound(ends.begin(), ends.end(), march_ends) - ends.begin());
    const auto input = std::to_string(chart.minutes), timeframe = chart.of_days ? std::string("1D") : input;
    const std::string name = "[a chart of " + timeframe + " from rows of " + input + ", the months " + months.name
        + "] ";
    Script script;
    if (script.set_native_security_feed("1M", file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), input, timeframe);
    if (!script.last_error().empty() || script.looks.size() != ends.size() || file.size() != 2) {
        std::cerr << "NOT COMPARED " << name << "expected " << ends.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const double close = file.back().close;
    for (std::size_t way = 0; way < 2; ++way) {
        std::size_t shown = 0;
        while (shown < ends.size() && script.looks[shown][way] != close) ++shown;
        std::size_t goes_on = shown;
        while (goes_on < ends.size() && script.looks[goes_on][way] == close) ++goes_on;
        if (shown == first && goes_on == ends.size()) continue;
        ok = false;
        std::cerr << "FAIL " << name << (way ? "made while it runs" : "in the script's text") << ": expected March's "
                  << close << " from the chart bar " << first + 1 << " to the last one, " << ends.size()
                  << ", got it from " << shown + 1 << " to " << goes_on << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Chart& chart : charts)
        for (const File& months : files) ok &= check(chart, months);
    return ok ? 0 : 1;
}
