#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The run's bars can begin ahead of the exchange's file, and what they trade there can lie in its first week. "Ahead of
// a file that begins with an opening this is a bar of its own" (docs/pages/mtf.md). Here a market has a night apart
// from its day, and that of a Monday trades on the Friday's evening. The weeks on file are cut at midnight of a place
// far behind it, on a Sunday. The data begin with such an evening. The file begins with the first whole week behind it,
// and so with the day part of that Monday. Neither this week nor the two weeks that it begins hold the evening, and no
// request shows them ahead of that day part. The evening is over with its last row. That is so for a request in the
// script's text and for one that the script makes while it runs, with a list of all trading days and without one.
//
// The rows can also be days, cut at midnight in UTC. A market is closed on a Monday, which nobody has told the run, and
// opens again on that evening. The first row has the evening alone. Its stamp stands for the Monday, and that lies a
// day ahead of the row's first price. The weeks and the months on file hold whole sessions, and each has the date of
// its first one, here that Tuesday. So the file begins with the first price of the data, and nothing trades ahead of
// it. "A daily row shows once it has ended" (the same page), and so does a longer one. The evening is no finished
// month, nor is it two weeks or a quarter: nothing shows before the Friday with which the first of these is over.
//
// The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Shown = std::pair<double, double>;  // the opening and the close; zeros for nothing

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp first = 19'723;  // 1 January 2024, a Monday
constexpr int all_together = 8;  // weeks

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request> asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Shown>> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = {bar.open, bar.close};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const char* zone, const char* hours, std::vector<Request> requests, bool made)
        : asked(std::move(requests)), during(made), now_(asked.size()) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
    }

    std::vector<Shown> now_;
};

// Midnight is five hours behind that of UTC there, and an hour after noon on this market.
Stamp day_there(const Bar& row) { return (row.timestamp - 5 * hour) / whole_day; }
Stamp midnight_there(const Bar& row) { return day_there(row) * whole_day + 5 * hour; }
// From a Sunday on. The evening at the beginning of the data has 0, and the first whole week 1.
Stamp week_there(const Bar& row) { return (day_there(row) + 8 - first) / 7; }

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
// A file of the bars with one key each. The first row of a bar gives its stamp.
template<class Key, class StampOf>
std::vector<Bar> on_file(const std::vector<Bar>& rows, const Key& key, const StampOf& stamp_of) {
    std::vector<Bar> file;
    for (const Held& held : with_one(rows, key)) {
        const double open = rows[held.from].open, close = rows[held.to - 1].close;
        file.push_back({open, close, open, close, static_cast<double>(held.to - held.from), stamp_of(rows[held.from])});
    }
    return file;
}

bool ran(const Script& script, std::size_t bars, const std::string& name) {
    if (script.last_error().empty() && script.reads.size() == bars) return true;
    std::cerr << "NOT COMPARED [" << name << "]: expected " << bars << " chart bars and no error, got "
              << script.reads.size() << " and '" << script.last_error() << "'\n";
    return false;
}
void say(const std::string& name, const Request& request, std::size_t row, const Shown& want, const Shown& got) {
    std::cerr << "FAIL [" << name << "] \"" << request.timeframe << "\" " << (request.ahead ? "with" : "without")
              << " lookahead, on row " << row + 1 << ": expected " << want.first << " to " << want.second << ", got "
              << got.first << " to " << got.second;
}

bool check(const char* hours, bool listed, bool during) {
    std::vector<Bar> rows;
    SessionDates list;
    for (Stamp date = first; date < first + 7 * all_together; ++date) {
        const Stamp weekday = (date - first) % 7, evening = date - (weekday ? 1 : 3);
        if (weekday > 4) continue;
        const auto begins = rows.size();
        const auto trade = [&](Stamp at) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at - 8 * hour});
        };
        for (Stamp at = 15; at < 29; ++at) trade(evening * whole_day + at * hour);
        for (Stamp at = 8; at < 13; ++at) trade(date * whole_day + at * hour + 3 * hour / 4);
        list.emplace_back(rows[begins].timestamp, rows.back().timestamp + hour);
    }
    const auto days = on_file(rows, day_there, midnight_there), all_weeks = on_file(rows, week_there, midnight_there);
    Script script("Etc/GMT-8", hours, {{"1W", false}, {"1W", true}, {"2W", false}, {"2W", true}}, during);
    if ((!listed || script.set_symbol_calendar(list))
        && script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()))
        && script.set_native_security_feed("1W", all_weeks.data() + 1, static_cast<int>(all_weeks.size()) - 1))
        script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    const auto name = std::string(hours) + (listed ? ", all days listed" : "")
        + (during ? ", made while it runs" : ", written in the script");
    if (!ran(script, rows.size(), name)) return false;
    bool ok = true;
    for (std::size_t i = 0; i < script.asked.size(); ++i) {
        const Request& request = script.asked[i];
        const int weeks = request.timeframe[0] - '0';
        const auto bars = with_one(rows, [&](const Bar& row) { return (week_there(row) + weeks - 1) / weeks; });
        std::size_t wrong = 0;
        // The data end inside the last one, or with it. Nothing tells which.
        for (std::size_t at = 0; at < bars.back().from; ++at) {
            const auto shows = [&](const Held& bar) { return request.ahead ? bar.from <= at : bar.to <= at + 1; };
            if (!shows(bars[0])) continue;
            std::size_t found = 0;
            while (shows(bars[found + 1])) ++found;
            const Shown want{rows[bars[found].from].open, rows[bars[found].to - 1].close};
            const auto& got = script.reads[at][i];
            if (got != want && !wrong++) say(name, request, at, want, got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " rows\n";
    }
    return ok;
}

// The Monday is the 18th of March, inside the second of two weeks and the last month of a quarter. April begins with a
// Monday, too, whose first hour is a Sunday's.
bool check_days(bool during) {
    constexpr Stamp closed = first + 77, end = first + 130;
    std::vector<Bar> hours;
    for (Stamp date = closed + 1; date <= end; ++date) {
        if ((date - first) % 7 > 4) continue;
        for (Stamp at = date * whole_day - hour; at < date * whole_day + 22 * hour; at += hour) {
            const auto price = static_cast<double>(hours.size() + 1);
            hours.push_back({price, price, price, price, 1, at});
        }
    }
    const auto date_of = [](const Bar& row) { return (row.timestamp + hour) / whole_day; };
    const auto its_date = [&](const Bar& row) { return date_of(row) * whole_day; };
    const auto rows = on_file(hours, [](const Bar& row) { return row.timestamp / whole_day; },
                              [](const Bar& row) { return row.timestamp / whole_day * whole_day; });
    const auto weeks = on_file(hours, [&](const Bar& row) { return (date_of(row) - first) / 7; }, its_date);
    const auto months = on_file(
        hours, [&](const Bar& row) { return native_calendar::native_civil_date(date_of(row)).month; }, its_date);
    Script script("Etc/GMT+6", "1700-1600", {{"2W", false}, {"M", false}, {"3M", false}}, during);
    if (script.set_native_security_feed("1W", weeks.data(), static_cast<int>(weeks.size()))
        && script.set_native_security_feed("1M", months.data(), static_cast<int>(months.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const std::string name = std::string("1700-1600, a chart of days")
        + (during ? ", made while it runs" : ", written in the script");
    if (!ran(script, rows.size(), name)) return false;
    bool ok = true;
    for (std::size_t i = 0; i < script.asked.size(); ++i) {
        const Request& request = script.asked[i];
        // The Fridays with which the first of each is over: of the same week, or the last one of March.
        const Stamp over = closed + (request.timeframe[1] == 'W' ? 4 : 11);
        std::size_t wrong = 0;
        for (std::size_t at = 0; rows[at].timestamp / whole_day < over; ++at) {
            const auto& got = script.reads[at][i];
            if (got != Shown{} && !wrong++) say(name, request, at, Shown{}, got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " rows\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const hours : {"1500-0500,0845-1345", "1500-0500,0845-1345:23456"})
        for (const bool listed : {false, true})
            for (const bool during : {false, true}) ok &= check(hours, listed, during);
    for (const bool during : {false, true}) ok &= check_days(during);
    return ok ? 0 : 1;
}
