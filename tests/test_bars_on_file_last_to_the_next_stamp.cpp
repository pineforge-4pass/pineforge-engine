#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A file can cut its days, weeks or months at the midnight of another place, inside the hours of its own market. Where
// the prices of the run's own bars show it, each of its bars lasts from its stamp to the next one" (docs/pages/mtf.md).
// So without lookahead a request shows the last bar whose last price has come by the end of the chart bar, and with
// lookahead the one that holds the opening of the chart bar. That is so on hours with a close between two days, on
// hours that have none and round the clock, with a list of all trading days and without one, on charts of minutes up to
// months, and for a request in the script's text as for one that the script makes while it runs. A week and a month
// without bars of their own are put together from the days, "each for the date that holds its stamp" (the same page).
// Only in the chart's own timeframe they are the chart's bars themselves then. Where the file ends ahead of the chart,
// what the date, the week or the month in which it ends still trades is a bar of the chart's own prices, and so is each
// later one. The dates and the prices are made up: the rows count from 1 on, and each trades at its number. A bar on
// file has the numbers of its first and its last row and as much volume as it has rows, and closes a quarter above.
// Three months have only two stamps inside a date. With other volumes their prices don't tell the cut, and the days on
// file do: "weeks and months that open and close with the days on file are cut as these days are" (the same page). Main
// ends such a month with its hours, up to a day before its last price was there.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

struct Market {
    const char *hours, *type, *rows;  // the last one is the timeframe of the rows
    int opens, closes, width;         // in minutes: from the midnight of a day's own date, and of a row
    int cut;                          // that is the midnight of the other place
    const char* files;                // the units of which the exchange can have bars that are cut inside these hours
    int days;                         // up to the end of a week
    bool every_day;                   // else the days are the weekdays
    bool ends = false;                // no date up to a later month has hours; asked on charts of minutes
};
// Hours without a close between two days that a file cuts at 18:00 stand in test_listed_days_cut_on_file.cpp.
constexpr Market markets[]{{"1430-2100", "stock", "30", 870, 1260, 30, 960, "DM", 65, false},
                           {"1800-1700", "futures", "60", -360, 1020, 60, 960, "DM", 65, false},
                           {"1700-1700", "forex", "60", -420, 1020, 60, 660, "DM", 65, false},
                           {"24x7", "crypto", "60", 0, 1440, 60, 960, "DWM", 91, true},
                           {"1430-2100:23456#20290331/#20290702/1430-2100:23456", "stock", "30", 870, 1260, 30, 960,
                            "DM", 65, false, true}};
constexpr Stamp minute = 60'000, day_ms = 1440 * minute;
// So many bars are missing where the file ends ahead of the chart.
constexpr std::size_t missing(char file) { return file == 'D' ? 12 : file == 'W' ? 2 : 1; }

// Day 0 is Monday, 1 January 2029.
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp date_of(const Market& market, int day) {
    return first_date + (market.every_day ? day : day / 5 * 7 + day % 5);
}
// Which day, week or month holds a date. The first row can lie on the Sunday before day 0.
constexpr Stamp period(char unit, Stamp date) {
    if (unit == 'D') return date;
    return unit == 'W' ? (date - first_date + 7) / 7 : native_calendar::native_civil_date(date).month;
}

// The first and the last row of a bar, and whether the exchange has it.
struct Held {
    int first, last;
    bool on_file;
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;  // the market's own date of each row
    SessionDates list;
};
Data data_of(const Market& market) {
    Data out;
    for (int day = 0; day < market.days; ++day) {
        const auto date = date_of(market, day), midnight = date * day_ms;
        for (int at = market.opens; at < market.closes; at += market.width) {
            const auto k = static_cast<double>(out.rows.size() + 1);
            out.rows.push_back({k, k, k, k, 1, midnight + at * minute});
            out.dates.push_back(date);
        }
        out.list.emplace_back(midnight + market.opens * minute, midnight + market.closes * minute);
    }
    return out;
}

// The bars that rows make which have the same `key`, one behind the other.
template<class Key>
std::vector<Held> joined(int count, bool on_file, const Key& key) {
    std::vector<Held> out;
    for (int row = 1; row <= count; ++row) {
        if (row == 1 || key(row) != key(row - 1)) out.push_back({row, row, on_file});
        else out.back().last = row;
    }
    return out;
}

// The bars that a request of `unit` shows beside such a file of `file`. `itself`: it is the chart's own timeframe, and
// the file has others.
std::vector<Held> bars_of(const Market& market, const Data& data, char file, char unit, bool ends_early,
                          bool itself = false) {
    const int count = static_cast<int>(data.rows.size());
    const auto own_date = [&](int row) { return data.dates[static_cast<std::size_t>(row) - 1]; };
    if (itself) return joined(count, false, [&](int row) { return period(unit, own_date(row)); });
    auto bars = joined(count, true, [&](int row) {
        const auto there = data.rows[static_cast<std::size_t>(row) - 1].timestamp + (1440 - market.cut) * minute;
        return period(file, there / day_ms);
    });
    if (ends_early) {
        bars.resize(bars.size() - missing(file));
        const int behind = bars.back().last;
        for (const Held& own : joined(count, false, [&](int row) { return period(file, own_date(row)); }))
            if (own.last > behind) bars.push_back({own.first > behind ? own.first : behind + 1, own.last, false});
    }
    if (file == unit) return bars;
    std::vector<Held> longer;
    Stamp before = 0;
    for (const Held& bar : bars) {
        const auto its = period(unit, own_date(bar.first));
        if (longer.empty() || its != before) longer.push_back(bar);
        else longer.back().last = bar.last;
        before = its;
    }
    return longer;
}

std::string text(int first, int last, bool on_file) {
    return std::to_string(first) + '-' + std::to_string(last) + (on_file ? "*" : "");
}
std::string shown(const Bar& bar) {
    if (bar.volume <= 0) return "nothing";
    const int last = static_cast<int>(bar.close);
    return text(static_cast<int>(bar.open), last, bar.close > last);
}

struct Request {
    char unit;
    bool ahead;  // with lookahead
};
// What it shows on a chart bar with these rows.
std::string expected(const std::vector<Held>& bars, bool ahead, int first, int last) {
    const Held* found = nullptr;
    for (const Held& bar : bars)
        if (ahead ? bar.first <= first : bar.last <= last) found = &bar;
    return found ? text(found->first, found->last, found->on_file) : "nothing";
}

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Bar>> reads;
    std::vector<std::pair<int, int>> rows;  // the first and the last row of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, const std::vector<Request>& requests, bool made)
        : asked(requests), during(made), now_(requests.size()) {
        set_syminfo_type(market.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), std::string(1, asked[i].unit), input_tf_, asked[i].ahead,
                                   false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::string timeframe(1, asked[i].unit);
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        rows.emplace_back(static_cast<int>(bar.open), static_cast<int>(bar.close));
    }

    std::vector<Bar> now_;
};

// `file`: the unit of the exchange's bars. `listed`: whether the run has the list of all trading days. `beside_days`:
// the exchange's days lie beside them, and both have the prices of the rows and other volumes.
bool check(const Market& market, char file, const std::string& chart, bool listed, bool during, bool ends_early,
           bool beside_days = false) {
    const auto name = std::string(market.hours) + ", the exchange's \"" + file + "\" cut at "
        + std::to_string(market.cut / 60) + ":00" + (ends_early ? ", which end ahead of the chart" : "")
        + (beside_days ? ", beside its days" : "") + (listed ? ", all days listed" : "") + ", chart " + chart
        + (during ? ", made while it runs" : ", written in the script");
    const auto data = data_of(market);
    std::vector<Request> asked;
    for (const char unit : {'D', 'W', 'M'})
        if (unit == file || (file == 'D' && !ends_early))
            for (const bool ahead : {false, true}) asked.push_back({unit, ahead});
    Script script(market, asked, during);
    const auto take = [&](char unit) {
        std::vector<Bar> bars;
        for (const Held& bar : bars_of(market, data, unit, unit, ends_early)) {
            if (!bar.on_file) continue;
            const double open = bar.first, close = bar.last + (beside_days ? 0 : 0.25);
            bars.push_back({open, close, open, close, beside_days ? 0.5 : bar.last - bar.first + 1,
                            data.rows[static_cast<std::size_t>(bar.first) - 1].timestamp});
        }
        return script.set_native_security_feed(std::string(1, unit), bars.data(), static_cast<int>(bars.size()));
    };
    if ((!listed || script.set_symbol_calendar(data.list)) && (!beside_days || take('D')) && take(file))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), market.rows, chart);
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const bool itself = asked[i].unit != file && chart == std::string("1") + asked[i].unit;
        auto bars = bars_of(market, data, file, asked[i].unit, ends_early, itself);
        // Only a close above the last row marks the exchange's bars.
        for (Held& bar : bars) bar.on_file = bar.on_file && !beside_days;
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t at = 0; at + 1 < script.reads.size(); ++at) {
            const auto [first, last] = script.rows[at];
            const auto want = expected(bars, asked[i].ahead, first, last), got = shown(script.reads[at][i]);
            if (want == got || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].unit << '"' << (asked[i].ahead ? " with lookahead" : "")
                      << " on the chart bar of rows " << first << '-' << last << ": expected " << want << ", got "
                      << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.reads.size() - 1 << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool listed : {false, true})
            for (const bool during : {false, true}) {
                for (const char file : std::string(market.files)) {
                    for (const char* const chart : {market.rows, "240", "1D", file == 'M' ? "1M" : "1W"})
                        if (!market.ends || *chart != '1') ok &= check(market, file, chart, listed, during, false);
                    ok &= check(market, file, market.rows, listed, during, true);
                }
                for (const char* const chart : {market.rows, "240", "1D", "1M"})
                    if (!market.ends || *chart != '1') ok &= check(market, 'M', chart, listed, during, false, true);
            }
    return ok ? 0 : 1;
}
