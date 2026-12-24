#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days and its weeks at one midnight. Then a Sunday has a short day, from the opening of the market
// in the evening up to that midnight, and each week on file begins with it. A chart of two weeks or of a month holds
// several of these weeks. A script that makes its request for "W" while it runs gets each of them over once, behind
// its Friday, with the close that the file has for it. "With lookahead off, a chart bar sees the last period that has
// ended by the chart bar's end. With lookahead on, it sees the period that holds the chart bar's start"
// (docs/pages/mtf.md), and close[1] is the close of the week in front of that one.
// The dates and the prices are made up: an hour opens at its number and closes half a point above it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// From a Monday to a Friday. The clocks go forward on a Sunday.
constexpr Stamp first_date = in_2029(1, 1), last_date = in_2029(7, 13), forward = in_2029(3, 11);

struct Data {
    std::vector<Bar> days, weeks;
};
// The market trades from 17:00 to 16:00 in Chicago. The file begins each day at `cut`, in hours of UTC.
Data data_of(int cut) {
    Data out;
    Stamp day = -1, week = -1;
    int number = 0;
    const auto add = [&](std::vector<Bar>& bars, Stamp& before, Stamp its, Stamp stamp) {
        const double opens = number, closes = number + 0.5;
        if (its != before) bars.push_back({opens, closes, opens, closes, 0, stamp});
        before = its;
        bars.back().high = bars.back().close = closes;
        bars.back().volume += 1;
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if ((date - first_date) % 7 > 4) continue;
        for (int at = -7; at < 16; ++at) {
            const Stamp utc = date * 24 + at + 6 - ((at < 0 ? date - 1 : date) < forward ? 0 : 1);
            const Stamp its = (utc - cut) / 24;
            ++number;
            add(out.days, day, its, (its * 24 + cut) * hour);
            add(out.weeks, week, (its - first_date + 1) / 7, (its * 24 + cut) * hour);
        }
    }
    return out;
}

struct Script final : source::PineStrategyHost {
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        std::vector<double> over;       // the closes of the finished weeks
        double shown = 0, before = 0;  // close and close[1]

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) {
                    shown = bar.close;
                    before = over.empty() ? 0 : over.back();
                }
                if (complete) over.push_back(bar.close);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    const bool ahead;  // with lookahead
    std::vector<double> over;
    std::vector<std::pair<double, double>> chart, reads;  // opening and close of each bar; close and close[1] there

    explicit Script(bool lookahead) : ahead(lookahead) {
        set_syminfo_type("futures");
        set_syminfo_timezone("America/Chicago");
        set_syminfo_session("1700-1600");
        runtime_contexts().enable_history();
    }

private:
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "W", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("W", ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        const Made& made = dynamic_cast<const Made&>(service.published(handle));
        chart.emplace_back(bar.open, bar.close);
        reads.emplace_back(made.shown, made.before);
        over = made.over;
    }
};

bool check(int cut, const std::string& timeframe, bool ahead) {
    const auto data = data_of(cut);
    const auto name = "days cut at " + std::to_string(cut) + ":00 UTC, a chart of " + timeframe + ", "
        + (ahead ? "with lookahead" : "without lookahead");
    Script script(ahead);
    if (script.set_native_security_feed("W", data.weeks.data(), static_cast<int>(data.weeks.size())))
        script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", timeframe);
    if (!script.last_error().empty() || script.chart.size() < 6) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.chart.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t ended = 0;  // the weeks that are over ahead of the last chart bar
    while (ended < data.weeks.size() && data.weeks[ended].close < script.chart.back().first) ++ended;
    if (script.over.size() < ended) {
        std::cerr << "FAIL [" << name << "]: expected " << ended << " finished weeks, got " << script.over.size()
                  << '\n';
        return false;
    }
    for (std::size_t week = 0; week < ended; ++week) {
        if (script.over[week] == data.weeks[week].close) continue;
        std::cerr << "FAIL [" << name << "] finished week " << week + 1 << ": expected the close "
                  << data.weeks[week].close << ", got " << script.over[week] << '\n';
        return false;
    }
    // Nothing tells whether the bars with which the data end go on.
    for (std::size_t bar = 0; bar + 1 < script.chart.size(); ++bar) {
        const auto& [opens, closes] = script.chart[bar];
        std::pair<double, double> want;
        for (const Bar& week : data.weeks)
            if (ahead ? week.open <= opens : week.close <= closes) want = {week.close, want.first};
        if (script.reads[bar] == want) continue;
        std::cerr << "FAIL [" << name << "] on the chart bar from " << opens << " to " << closes << ": expected "
                  << want.first << " behind " << want.second << ", got " << script.reads[bar].first << " behind "
                  << script.reads[bar].second << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    // Midnight UTC, and Chicago's own in summer.
    for (const int cut : {0, 5})
        for (const char* const timeframe : {"2W", "1M"})
            for (const bool ahead : {false, true}) ok &= check(cut, timeframe, ahead);
    return ok ? 0 : 1;
}
