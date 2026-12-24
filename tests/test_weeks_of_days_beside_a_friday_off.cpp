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

// The exchange's file of days can be cut at a midnight inside the hours. "A week or a month without bars of its own is
// made of such days, each for the date of its first row. On a day off that the run knows, this is the next trading
// date" (docs/pages/mtf.md). On a Friday off the market can trade up to noon, for the Monday behind it. Its bar on file
// begins the next week then. The week, the two weeks and the month in front of it end with the Thursday's bar, which
// has the first hours of that session. That is so for a request in the script's text and for one that the script makes
// while it runs, with lookahead and without it.
//
// The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Shown = std::pair<double, double>;  // the opening and the close; zeros for nothing

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// A Monday and a Friday.
constexpr Stamp first = in_2029(1, 1), last = in_2029(4, 27);
// One Friday ends the second of two weeks, and the other one a month.
constexpr Stamp of_two_weeks = in_2029(2, 9), of_a_month = in_2029(3, 30);
constexpr bool off(Stamp date) { return date == of_two_weeks || date == of_a_month; }

std::int32_t written(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10'000 + civil.month * 100 + civil.day);
}

struct Request {
    const char* timeframe;
    int weeks;  // 0 for a month
    bool ahead;  // with lookahead
};
constexpr Request asked[]{{"W", 1, false}, {"W", 1, true}, {"2W", 2, false},
                          {"2W", 2, true}, {"M", 0, false}, {"M", 0, true}};

struct Script final : source::PineStrategyHost {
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

    explicit Script(bool made) : during(made) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session("1700-1600");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < std::size(asked); ++i) {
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

    std::vector<Shown> now_ = std::vector<Shown>(std::size(asked));
};

// A bar holds the rows from one place up to another one, which is that of the next bar.
struct Held {
    std::size_t from, to;
};
template<class Key>
std::vector<Held> with_one(std::size_t rows, const Key& key) {
    std::vector<Held> bars;
    for (std::size_t row = 0; row < rows; ++row) {
        if (row == 0 || key(row) != key(row - 1)) bars.push_back({row, row});
        bars.back().to = row + 1;
    }
    return bars;
}

bool check(bool during) {
    std::vector<Bar> rows;
    std::vector<Stamp> dates;  // for which each row trades
    Script script(during);
    bool ready = true;
    // By UTC the market opens at 22:00 on the evening before and closes at 21:00.
    const auto trade = [&](Stamp date, Stamp from, Stamp until) {
        for (Stamp at = from; at < until; at += hour) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at});
            dates.push_back(date);
        }
    };
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4 || off(date)) continue;
        const Stamp opens = date * whole_day - 2 * hour;
        if (off(date - 3)) {
            trade(date, opens - 3 * whole_day, (date - 3) * whole_day + 17 * hour);
            ready = script.add_session_holiday(written(date - 3))
                && script.add_session_correction(written(date), "1700F4-1200F3,1700-1600") && ready;
        }
        if (off(date + 1)) ready = script.add_session_correction(written(date), "1700-1200") && ready;
        trade(date, opens, date * whole_day + (off(date + 1) ? 17 : 21) * hour);
    }
    // A day on file lasts from midnight to midnight by UTC, and a Sunday's has two hours.
    const auto days = with_one(rows.size(), [&](std::size_t row) { return rows[row].timestamp / whole_day; });
    std::vector<Bar> file;
    std::vector<Stamp> counts;  // for each row: the date that holds the opening of its day on file
    for (const Held& day : days) {
        const double open = rows[day.from].open, close = rows[day.to - 1].close;
        file.push_back({open, close, open, close, static_cast<double>(day.to - day.from),
                        rows[day.from].timestamp / whole_day * whole_day});
        counts.insert(counts.end(), day.to - day.from, dates[day.from]);
    }
    ready = script.set_native_security_feed("1D", file.data(), static_cast<int>(file.size())) && ready;
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    const std::string name = during ? "made while it runs" : "written in the script";
    if (!ready || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        const Request& request = asked[i];
        const auto bars = with_one(rows.size(), [&](std::size_t row) {
            return request.weeks ? (counts[row] - first) / 7 / request.weeks
                                 : Stamp{native_calendar::native_civil_date(counts[row]).month};
        });
        std::size_t wrong = 0;
        // The data begin and end with a bar of each, and nothing tells whether the last one goes on.
        for (std::size_t at = 0; at < bars.back().from; ++at) {
            const auto shows = [&](const Held& bar) { return request.ahead ? bar.from <= at : bar.to <= at + 1; };
            std::size_t found = 0;
            while (shows(bars[found + 1])) ++found;
            if (!found) continue;
            const Shown want{rows[bars[found].from].open, rows[bars[found].to - 1].close};
            const auto& got = script.reads[at][i];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << request.timeframe << "\" "
                      << (request.ahead ? "with" : "without") << " lookahead, on row " << at + 1 << ": expected "
                      << want.first << " to " << want.second << ", got " << got.first << " to " << got.second;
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
    for (const bool during : {false, true}) ok &= check(during);
    return ok ? 0 : 1;
}
