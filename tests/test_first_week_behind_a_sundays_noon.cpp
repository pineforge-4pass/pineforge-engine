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

// A share trades from 9:30 to 16:00, five hours behind UTC, and the exchange's file of its days is cut at midnight in
// the Far East, at 11:00 there. "Each of its bars lasts from its stamp to the next one", and "a week or a month without
// bars of its own is made of such days, each for the date of its first row" (docs/pages/mtf.md). So the day that begins
// a week is stamped on the Sunday, at 11:00, and holds the first hours of Monday. Nothing has traded between that stamp
// and Monday's opening. Data that begin with this opening have all of the first day, of the first week and of a month
// that begins with it, and each request shows them, whether the file begins with the data or weeks ahead of them.
//
// A week or a month that has begun ahead of the data has no value, as beside every other file.
//
// The dates and the prices are made up: each row of half an hour trades at its number, counted from the first one of
// the data on.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Shown = std::pair<int, int>;  // the first and the last row of a bar; {0, 0} shows nothing

constexpr int whole_day = 1440, opens = 570, closes = 960, cut = 660;  // in minutes
constexpr int rows_a_day = (closes - opens) / 30;
// Date 0 is Monday, 1 January 2029. The data go on to a Friday in March.
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int february = 31, march = 59, last_date = 67;
constexpr Stamp at(int date, int minutes) {
    return ((first_date + date) * whole_day + minutes + 300) * Stamp{60'000};
}
constexpr bool weekday(int date) { return (date + 70) % 7 < 5; }

constexpr const char* asked[]{"1D", "1W", "2W", "1M", "2M"};
enum Way { ordinary, ahead, made, made_ahead };
constexpr const char* way_names[]{"without lookahead", "with lookahead", "without lookahead, made during the run",
                                  "with lookahead, made during the run"};
constexpr std::size_t requests = std::size(asked) * std::size(way_names);

struct Script final : source::PineStrategyHost {
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown shown{};

        explicit Made(source::PineRuntimeSecurityCursor its) : cursor(std::move(its)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on)
                    shown = {static_cast<int>(bar.open), static_cast<int>(bar.close)};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    std::vector<std::vector<Shown>> reads;

    explicit Script(const char* hours) {
        set_syminfo_type("stock");
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    std::vector<Shown> now_ = std::vector<Shown>(requests);

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asked); ++i)
            for (const Way way : {ordinary, ahead})
                register_security_eval(static_cast<int>(i * std::size(way_names) + way), asked[i], input_tf_,
                                       way == ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || place % std::size(way_names) == ahead)
            now_[place] = {static_cast<int>(bar.open), static_cast<int>(bar.close)};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < std::size(asked); ++i)
            for (const Way way : {made, made_ahead}) {
                const auto place = i * std::size(way_names) + way;
                const auto handle = service.get_or_create({place + 1, asked[i], service.active_context()}, [&] {
                    return std::make_unique<Made>(
                        make_runtime_security_cursor(std::string(asked[i]), way == made_ahead, false, false));
                });
                service.advance(handle, runtime_security_frontier());
                now_[place] = dynamic_cast<const Made&>(service.published(handle)).shown;
            }
        reads.push_back(now_);
    }
};

// A trade of the market.
struct Row {
    Bar bar;
    int date;
    int stamped;     // the date at whose cut the day on file is stamped that holds it
    int counts_for;  // the date of that day's first row
};

// The bar of this timeframe that holds the row. Weeks and months are counted from the first of the year on.
int period_of(const std::string& timeframe, const Row& row) {
    if (timeframe == "1D") return row.stamped;
    const int count = timeframe[0] - '0', date = row.counts_for;
    const int single = timeframe[1] == 'W' ? (date + 700) / 7 - 100
        : date < 0 ? -1 : date < february ? 0 : date < march ? 1 : 2;
    return (single + 100) / count - 100 / count;
}

bool check(const char* hours, int begins, int weeks_ahead) {
    std::vector<Row> all;  // from ten weeks ahead of the data on
    int number = 0;
    for (int date = begins - 70; date <= last_date; ++date)
        for (int minutes = opens; weekday(date) && minutes < closes; minutes += 30) {
            number += date >= begins;
            const double price = date < begins ? -1 : number;
            // Up to the cut the rows lie in the day on file of the date before. That of a Sunday has Monday's alone.
            const int stamped = minutes < cut ? date - 1 : date;
            all.push_back({{price, price, price, price, 1, at(date, minutes)}, date, stamped,
                           weekday(stamped) ? stamped : date});
        }
    std::vector<Bar> rows, days;
    int last = -1000;
    for (const auto& row : all) {
        if (row.date >= begins) rows.push_back(row.bar);
        if (row.date < begins - 7 * weeks_ahead) continue;
        if (row.stamped != last) {
            days.push_back(row.bar);
            days.back().timestamp = at(row.stamped, cut);
        } else {
            days.back().high = days.back().close = row.bar.close;
            days.back().volume += 1;
        }
        last = row.stamped;
    }
    Script script(hours);
    const int count = static_cast<int>(rows.size());
    const auto name = std::string("[") + hours + ", the data begin on date " + std::to_string(begins) + ", "
        + std::to_string(weeks_ahead) + " weeks ahead of them on file] ";
    const bool taken = script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    if (taken) script.run(rows.data(), count, "30", "30");
    if (!taken || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << script.reads.size() << " of " << count << " bars, '"
                  << script.last_error() << "'\n";
        return false;
    }
    const std::size_t from = all.size() - rows.size();
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        const std::string timeframe = asked[i];
        const auto of = [&](std::size_t row) { return period_of(timeframe, all[from + row]); };
        // The bar in which the data begin is whole if the market's last trade ahead of them lies in another one.
        const auto whole = [&](std::size_t row) { return of(row) != period_of(timeframe, all[from - 1]); };
        // The data can end inside the last period.
        std::size_t end = rows.size();
        while (end > 0 && of(end - 1) == of(rows.size() - 1)) --end;
        for (std::size_t way = 0; way < std::size(way_names); ++way) {
            const bool shows_ahead = way == ahead || way == made_ahead;
            Shown want{};
            int wrong = 0;
            for (std::size_t row = 0; row < end; ++row) {
                const bool begins_here = row == 0 || of(row) != of(row - 1), ends_here = of(row + 1) != of(row);
                if (whole(row) && (shows_ahead ? begins_here : ends_here)) {
                    auto first = row, until = row;
                    while (first > 0 && of(first - 1) == of(row)) --first;
                    while (until + 1 < rows.size() && of(until + 1) == of(row)) ++until;
                    want = {static_cast<int>(first) + 1, static_cast<int>(until) + 1};
                }
                const auto got = script.reads[row][i * std::size(way_names) + way];
                if (got == want || wrong++) continue;
                std::cerr << "FAIL " << name << '"' << timeframe << "\" " << way_names[way] << " on row " << row + 1
                          << ": expected the rows " << want.first << " to " << want.second << ", got " << got.first
                          << " to " << got.second << '\n';
            }
            if (wrong) {
                ok = false;
                std::cerr << "  wrong on " << wrong << " of " << end << " rows\n";
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // The data begin with the first Monday of a year, with the next one, and on a Wednesday.
    for (const char* const hours : {"0930-1600", "0930-1600:23456"})
        for (const int begins : {0, 7, 2})
            for (const int weeks_ahead : {0, 4}) ok &= check(hours, begins, weeks_ahead);
    return ok ? 0 : 1;
}
