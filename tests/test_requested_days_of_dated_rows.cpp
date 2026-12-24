#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

// A row of a daily file can be stamped at midnight, at the exchange or in UTC. That carries only a date,
// and the row belongs to it (docs/pages/upgrading-2.0.md). So a request of "2D" or "3D" on a chart of such
// rows holds the two or three dates that time() and timeframe.change() count there from the first trading
// date of the year (tests/test_rows_stamped_beside_their_day.cpp). A run that lists all of its trading days
// has the same requested bars as one that lists none, if the list names the dates of the file. With the list
// it is so where the day before still trades at the stamp, too. The same goes for a request that is written
// in the script and for one that it makes while it runs, with lookahead and without, over history and live.
// The dates and the prices are made up: a price is the number of its row in the file.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// `minutes` count from midnight of the date in New York. From 10 March to 1 November that is four hours
// behind UTC, and five hours in the rest of the year.
constexpr Stamp local(Stamp date, int minutes) {
    const bool summer = date > on(3, 9) && date < on(11, 2);
    return (date * 1440 + minutes + (summer ? 240 : 300)) * minute;
}

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from midnight
};
constexpr Market by_day{"0930-1600", 570, 960};
// In winter it still trades at midnight UTC, which is 19:00 there.
constexpr Market early_and_late{"0400-2000", 240, 1200};

enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc };
constexpr const char* stamp_names[]{"at the opening", "at midnight", "at midnight UTC"};

// The trading dates of the year, from Monday to Friday. The first of January is one of them.
std::vector<Stamp> trading_dates() {
    std::vector<Stamp> dates;
    for (Stamp date = on(1, 1); date <= on(12, 31); ++date)
        if ((date + 3) % 7 < 5) dates.push_back(date);
    return dates;
}

// A file has twelve dates and begins behind so many of the year: two and three days begin there, too.
constexpr std::size_t rows_in_file = 12, warmup = 6;
constexpr std::size_t starts[]{6, 126};  // in January and in June

struct File {
    const Market& market;
    Stamped stamped;
    bool listed, live;
    std::size_t start;
};

struct Ask {
    std::size_t days;
    bool ahead, made;  // with lookahead; by the script while it runs
};
constexpr Ask asks[]{{2, false, false}, {2, true, false}, {2, false, true}, {2, true, true},
                     {3, false, false}, {3, true, false}, {3, false, true}, {3, true, true}};
constexpr std::size_t count = std::size(asks);

std::string timeframe_of(const Ask& ask) { return std::to_string(ask.days) + 'D'; }

struct Read {
    double open = 0, close = 0;
    bool operator==(const Read& other) const { return open == other.open && close == other.close; }
};
std::ostream& operator<<(std::ostream& out, const Read& read) { return out << read.open << " to " << read.close; }

struct Chart final : source::PineStrategyHost {
    std::vector<Read> shown = std::vector<Read>(count);
    std::vector<std::vector<Read>> reads;  // of each chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i)
            if (!asks[i].made)
                register_security_eval(static_cast<int>(i), timeframe_of(asks[i]), input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        take(static_cast<std::size_t>(id), bar, complete);
    }
    void on_source_bar(const Bar& bar) override {
        const auto index = static_cast<std::uint64_t>(reads.size());
        for (std::size_t i = 0; i < count; ++i) {
            if (!asks[i].made) continue;
            auto& cursor = cursors_[i];
            if (!cursor)
                cursor.emplace(make_runtime_security_cursor(timeframe_of(asks[i]), asks[i].ahead, false, false, false));
            cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
                source::PineRuntimeSecurityScope scope(*this, *cursor);
                take(i, requested, complete);
            }, [] {});
        }
        reads.push_back(shown);
    }

private:
    std::optional<source::PineRuntimeSecurityCursor> cursors_[count];

    void take(std::size_t i, const Bar& bar, bool complete) {
        if (complete || asks[i].ahead) shown[i] = {bar.open, bar.close};
    }
};

// What a request shows on a row of the file. With lookahead a live bar knows the rows so far.
Read wanted(const Ask& ask, std::size_t row, bool live) {
    auto first = row - row % ask.days;
    auto last = first + ask.days - 1;
    if (ask.ahead) {
        if (live && row >= warmup) last = row;
    } else if (row != last) {
        if (first == 0) return {};
        last = first - 1;
        first -= ask.days;
    }
    return {static_cast<double>(first + 1), static_cast<double>(last + 1)};
}

bool check(const File& file) {
    const auto dates = trading_dates();
    std::vector<Bar> rows;
    for (std::size_t i = 0; i < rows_in_file; ++i) {
        const auto date = dates[file.start + i];
        const double price = static_cast<double>(i + 1);
        const auto stamp = file.stamped == AtMidnightUtc ? date * 1440 * minute
            : local(date, file.stamped == AtMidnight ? 0 : file.market.opens);
        rows.push_back({price, price, price, price, 1, stamp});
    }
    Chart chart;
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session(file.market.hours);
    chart.set_syminfo_type("stock");
    bool ok = true;
    if (file.listed) {
        std::vector<SessionDates::value_type> days;
        for (const auto date : dates)
            days.emplace_back(local(date, file.market.opens), local(date, file.market.closes));
        ok = chart.set_symbol_calendar(days);
    }
    if (ok && file.live) {
        ok = chart.stream_begin(rows.data(), static_cast<int>(warmup), "1D", "1D");
        for (auto i = warmup; ok && i < rows.size(); ++i) ok = chart.stream_push_bar(rows[i]);
        ok = ok && chart.stream_end(false);
    } else if (ok) {
        chart.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    }
    const auto name = std::string("hours ") + file.market.hours + ", stamped " + stamp_names[file.stamped]
        + (file.start == starts[0] ? " in winter" : " in summer")
        + (file.listed ? ", all trading days listed" : ", nothing listed") + (file.live ? ", live" : ", over history");
    if (!ok || chart.last_run_status() != 0 || !chart.last_error().empty() || chart.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " chart bars without an error, got "
                  << chart.reads.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto& ask = asks[i];
        std::size_t wrong = 0, where = 0;
        for (std::size_t row = 0; row < rows.size(); ++row)
            if (!(chart.reads[row][i] == wanted(ask, row, file.live)) && !wrong++) where = row;
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", \"" << timeframe_of(ask) << "\" "
                  << (ask.made ? "made during the run" : "written in the script") << (ask.ahead ? ", lookahead" : "")
                  << ": " << wrong << " of " << rows.size() << " chart bars, first number " << where + 1
                  << ": expected the rows " << wanted(ask, where, file.live) << ", got " << chart.reads[where][i]
                  << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const std::size_t start : starts)
        for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc})
            for (const bool live : {false, true}) {
                for (const bool listed : {false, true}) ok &= check({by_day, stamped, listed, live, start});
                // Friday still trades at midnight UTC in winter, and a live run asks for a row there.
                if (!live || stamped != AtMidnightUtc) ok &= check({early_and_late, stamped, true, live, start});
            }
    return ok ? 0 : 1;
}
