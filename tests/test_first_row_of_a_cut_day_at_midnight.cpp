#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's file can cut its days at one time inside the hours, here an hour ahead of the market's own midnight.
// "A daily row shows once it has ended" (docs/pages/mtf.md), and such a day ends with the last price ahead of the cut.
// The file can stamp each day with its first row. In a thin market nothing may trade in the hour behind the cut, and
// then that row lies at midnight by chance, or later, also on two days one behind the other. The day in front still
// ends with its own last row, and no request shows the next one before that is over.
//
// Another file dates whole days with the market's midnight. That cuts none of them, also where the clocks change and
// this midnight comes an hour sooner or later by UTC. On rows of four hours nothing trades between the two times.
//
// All that is so for a request in the script's text and for one that the script makes while it runs, with a list of all
// trading days and without one. With these hours a bar "waits for the chart bar that reaches its end, or for the first
// one behind it" (docs/pages/timeframes.md). Without a list the run can't tell that the row behind a day is missing.
// There it can be the first one behind it.
//
// The dates and the prices are made up: the rows count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp first = in_2029(1, 1);  // a Monday
constexpr int weeks = 6;
// How many hours behind the cut have no row on this date.
constexpr int without_rows(Stamp date) {
    switch (date - first) {
        case 7 + 2: case 7 + 3: case 14 + 4: case 21 + 2: return 1;
        case 21 + 1: return 2;
        default: return 0;
    }
}

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the request is made while the script runs
    std::vector<double> reads;  // the close that it shows, 0 for none

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double value = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete) value = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const char* zone, bool made) : during(made) {
        set_syminfo_type("forex");
        set_syminfo_timezone(zone);
        set_syminfo_session("1700-1700");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during) register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar.close;
    }
    void on_source_bar(const Bar&) override {
        if (during) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("D", false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_ = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
    }

    double now_ = 0;
};

// A bar holds the rows from one place up to another one, which is that of the next bar.
struct Held {
    std::size_t from, to;
};
template<class Key>
std::vector<Held> with_one(const std::vector<Bar>& rows, const Key& key) {
    std::vector<Held> bars;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        if (row == 0 || key(rows[row]) != key(rows[row - 1])) bars.push_back({row, row});
        bars.back().to = row + 1;
    }
    return bars;
}

struct Market {
    std::vector<Bar> rows;
    SessionDates list;
    std::vector<Held> days;  // the bars on file
    std::vector<Bar> file;
    int row_hours = 0;

    // Takes the rows of a date from its opening on, but for those `without` that lie from `gap` on.
    void trade(Stamp opens, int length, Stamp gap = 0, int without = 0) {
        list.emplace_back(opens, opens + whole_day);
        for (Stamp at = opens; at < opens + whole_day; at += length * hour) {
            if (gap <= at && at < gap + without * hour) continue;
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at});
        }
        row_hours = length;
    }
    void put(const Held& day, Stamp stamp) {
        const double open = rows[day.from].open, close = rows[day.to - 1].close;
        days.push_back(day);
        file.push_back({open, close, open, close, static_cast<double>(day.to - day.from), stamp});
    }
};

// Whether "D" shows the newest day that is over, on a chart whose bars take so many hours. `counts`: whether to compare
// it while this day on file is the newest one.
template<class Counts>
bool check(const Market& market, const std::string& what, const char* zone, int chart_hours, bool listed, bool during,
           const Counts& counts) {
    Script script(zone, during);
    if ((!listed || script.set_symbol_calendar(market.list))
        && script.set_native_security_feed("1D", market.file.data(), static_cast<int>(market.file.size())))
        script.run(market.rows.data(), static_cast<int>(market.rows.size()), std::to_string(60 * market.row_hours),
                   std::to_string(60 * chart_hours));
    // The chart counts its bars from the opening of each date.
    const auto opens = [&](const Bar& row) {
        const auto* const day = dated_session(market.list, row.timestamp);
        return day->first + (row.timestamp - day->first) / (chart_hours * hour) * (chart_hours * hour);
    };
    const auto chart = with_one(market.rows, opens);
    const auto name = what + ", a chart of " + std::to_string(chart_hours)
        + (listed ? " hours, all days listed" : " hours")
        + (during ? ", made while it runs" : ", written in the script");
    if (!script.last_error().empty() || script.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0, compared = 0;
    for (std::size_t at = 0; at + 1 < chart.size(); ++at) {
        std::size_t over = 0;
        while (market.days[over].to <= chart[at].to) ++over;
        if (over < 2 || !counts(market.file[over - 1])) continue;
        const auto behind = market.days[over - 1].to;
        const Stamp gap = market.rows[behind].timestamp - market.rows[behind - 1].timestamp - market.row_hours * hour;
        if (!listed && behind == chart[at].to && gap > 0 && gap < whole_day) continue;
        ++compared;
        const double want = market.file[over - 1].close, got = script.reads[at];
        if (got == want || wrong++) continue;
        std::cerr << "FAIL [" << name << "] on the rows " << chart[at].from + 1 << " to " << chart[at].to
                  << ": expected the day that closes at " << want << ", got " << got;
    }
    if (wrong) std::cerr << "; wrong on " << wrong << " of " << compared << " chart bars\n";
    return !wrong && compared;
}

// By UTC the market opens at 22:00 on the evening before, and the file cuts its days at 4:00.
Market with_late_rows() {
    Market market;
    for (Stamp date = first; date < first + 7 * weeks; ++date)
        if ((date - first) % 7 < 5)
            market.trade(date * whole_day - 2 * hour, 1, date * whole_day + 4 * hour, without_rows(date));
    for (const Held& day : with_one(market.rows, [](const Bar& row) { return (row.timestamp - 4 * hour) / whole_day; }))
        market.put(day, market.rows[day.from].timestamp);
    return market;
}

// Three weeks on each side of the Sunday on which the clocks change. Midnight at the exchange is 5 hours behind that of
// UTC in winter, and 4 in summer.
Market with_dates_alone(Stamp change, bool back, int row_hours) {
    Market market;
    for (Stamp date = change - 20; date < change + 20; ++date) {
        if ((date - first) % 7 > 4) continue;
        const Stamp midnight = date * whole_day + ((date < change) != back ? 5 : 4) * hour;
        const auto begins = market.rows.size();
        market.trade(midnight - 7 * hour, row_hours);
        market.put({begins, market.rows.size()}, midnight);
    }
    return market;
}
}  // namespace

int main() {
    // The short day of a Sunday counts for Monday, and this test says nothing of the hours up to its end.
    const auto no_short_day = [](const Bar& day) { return day.volume > 6; };
    const auto each = [](const Bar&) { return true; };
    const auto late = with_late_rows();
    bool ok = true;
    for (const bool listed : {false, true})
        for (const bool during : {false, true}) {
            for (const int chart_hours : {1, 4})
                ok &= check(late, "days cut an hour ahead of midnight", "Etc/GMT+5", chart_hours, listed, during,
                            no_short_day);
            for (const int row_hours : {1, 4}) {
                ok &= check(with_dates_alone(in_2029(3, 11), false, row_hours), "dates alone in spring",
                            "America/New_York", row_hours, listed, during, each);
                ok &= check(with_dates_alone(in_2029(11, 4), true, row_hours), "dates alone in autumn",
                            "America/New_York", row_hours, listed, during, each);
            }
        }
    return ok ? 0 : 1;
}
