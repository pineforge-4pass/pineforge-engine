#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A market trades on a Saturday that its hours leave out, and the run is told of it by hours for that date.
// "Only a live run that nobody has told of the Saturday gives the week and the month out on Friday"
// (docs/pages/mtf.md). So here a requested week and a requested month end with the Saturday's last row, in a
// live run as in one over all rows, and never show an end without that date. It is the same on a chart of
// hours, of days and of weeks, from rows of an hour and of a day, for a request that is written in the script
// and for one that is made while it runs, and also where a night stands in front of the day and ends before
// the Saturday's day part opens.
//
// The dates and the hours are made up, and each row trades at its number, so "120-161" is a bar of the rows
// 120 to 161.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// Dates of 2032 in days since 1970. The Saturday is the last day of January.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2032, month, day); }
constexpr Stamp first = on(1, 1), saturday = on(1, 31), last = on(2, 11);
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
static_assert(weekday(saturday) == 5);

struct Market {
    const char* hours;
    int opens, closes;           // in minutes of the date,
    int evening = 0, night = 0;  // and those of the night in front of it, in minutes of the date before
};

constexpr const char* timeframes[]{"W", "M"};
constexpr std::size_t requests = std::size(timeframes);

Stamp period_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "W") return (date + 3) / 7;
    if (timeframe != "M") return date;
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month;
}

std::string bar_of(double open, double close) {
    return std::to_string(static_cast<int>(open)) + '-' + std::to_string(static_cast<int>(close));
}

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string value = "-";

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = bar_of(bar.open, bar.close); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// What the requests read on each bar of the chart: first the written ones, then those that it makes.
struct Script final : source::PineStrategyHost {
    std::vector<std::vector<std::string>> reads;

    explicit Script(const char* hours) : now_(requests, "-") {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_string("tickerid", "TEST:SATURDAY");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), std::string(timeframes[i]), input_tf_, false, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        now_[static_cast<std::size_t>(id)] = bar_of(bar.open, bar.close);
    }
    void on_source_bar(const Bar&) override {
        reads.push_back(now_);
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < requests; ++i) {
            const auto handle = service.get_or_create({100 + i, timeframes[i], service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframes[i], false, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            reads.back().push_back(dynamic_cast<Made&>(service.published(handle)).value);
        }
    }

    std::vector<std::string> now_;
};

bool check(const Market& market, const std::string& rows_tf, const std::string& chart, bool live) {
    const bool of_days = rows_tf == "1D";
    std::vector<Bar> rows;
    std::vector<Stamp> dates;  // the trading date of each row
    std::size_t known = 0;     // the rows that a live run has at its begin, up to the Wednesday
    Stamp before = first - 1;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 4 && date != saturday) continue;
        if (date == saturday - 2) known = rows.size();
        const auto add = [&](Stamp day, int from, int until) {
            for (int at = from; at < until; at += of_days ? 1440 : 60) {
                const double price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, (day * 1440 + at) * minute});
                dates.push_back(date);
            }
        };
        // A row of a day has the time of its opening.
        if (market.night) add(before, market.evening, market.night);
        if (!of_days || !market.night) add(date, market.opens, market.closes);
        before = date;
    }
    std::vector<std::size_t> ends;  // the last row of each chart bar
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const bool goes_on = i + 1 < rows.size() && chart != "60"
            && period_of(chart, dates[i]) == period_of(chart, dates[i + 1]);
        if (!goes_on) ends.push_back(i);
    }

    Script run(market.hours);
    bool taken = run.add_session_correction(20320131, market.hours);
    if (!live) {
        run.run(rows.data(), static_cast<int>(rows.size()), rows_tf, chart);
    } else {
        taken = taken && run.stream_begin(rows.data(), static_cast<int>(known), rows_tf, chart);
        for (auto i = known; taken && i < rows.size(); ++i) taken = run.stream_push_bar(rows[i]);
        taken = taken && run.stream_end(false);
    }
    const std::string name = std::string(live ? "live" : "all rows at once") + ", " + market.hours + ", chart " + chart
        + " of rows of " + rows_tf;
    if (!taken || run.last_run_status() != 0 || !run.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": '" << run.last_error() << "'\n";
        return false;
    }

    // The last period that is over with this row, from its first row to its last one.
    const auto whole = [&](const std::string& timeframe, std::size_t row) -> std::string {
        const auto same = [&](std::size_t a, std::size_t b) {
            return period_of(timeframe, dates[a]) == period_of(timeframe, dates[b]);
        };
        if (row + 1 < rows.size() && same(row, row + 1)) {
            while (row && same(row, row - 1)) --row;
            if (!row) return "-";
            --row;
        }
        auto from = row;
        while (from && same(from, from - 1)) --from;
        return bar_of(rows[from].open, rows[row].close);
    };
    bool ok = true;
    for (std::size_t i = 0; i < 2 * requests; ++i) {
        const std::string timeframe = timeframes[i % requests];
        std::string wanted, got;
        // From the Wednesday before the Saturday on, up to the week behind it.
        for (std::size_t bar = 0; bar < ends.size(); ++bar) {
            if (dates[ends[bar]] < saturday - 3 || dates[ends[bar]] > saturday + 9) continue;
            // On a chart of hours the last row of each day says it all.
            if (chart == "60" && dates[ends[bar]] == dates[ends[bar] + 1]) continue;
            wanted += ' ' + whole(timeframe, ends[bar]);
            got += ' ' + (bar < run.reads.size() ? run.reads[bar][i] : std::string("nothing"));
        }
        if (wanted == got) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", " << timeframe << (i < requests ? "" : ", made during the run")
                  << ":\n  expected" << wanted << "\n  got     " << got << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : {Market{"0930-1600", 570, 960}, Market{"1500-0500,0845-1345", 525, 825, 900, 1740}})
        for (const bool live : {false, true}) {
            for (const char* chart : {"60", "D", "W"}) ok = check(market, "60", chart, live) && ok;
            for (const char* chart : {"1D", "W"}) ok = check(market, "1D", chart, live) && ok;
        }
    return ok ? 0 : 1;
}
