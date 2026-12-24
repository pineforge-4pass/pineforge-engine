#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// With a night in front of the day an exchange can trade the evening ahead of its days off and count it for the
// weekday behind that evening, though it is off. So its last week and its last month before a long break can end with
// that night, and a file that stamps each bar where it ends has them at the end of it. The run isn't told of the days
// off. By its rows the night counts for the first date behind the break, while the exchange's own days beside it have
// a bar for the night alone. The weeks and the months can also be on file without these days.
//
// All the same "no script sees a price before its chart has it" (docs/pages/mtf.md). The week isn't over ahead of its
// stamp, and with lookahead it shows on each bar of that night: the next one of the file opens behind it. Without
// lookahead it may show a chart bar late there, for by the usual hours its last weekdays are still to come.
//
// Other files stamp the same bars where they open, or at a midnight that names their first date. There only a day on
// file says that the night stood alone. The days can be missing, or the midnight of another place cuts them, and the
// one that is cut behind the night has it like any other. Then the weeks and the months tell it by their prices: "a
// chart bar sees the last period that has ended by the chart bar's end" (the same page), so the old one goes on up to
// the last row of the night. Before, it was over with its last day and showed the price with which the night ended
// hours ahead, and with lookahead the night showed a week that opened days later. The break can also fill one week.
// Its bar on file has nothing but the night in front of it then. In front of a single Friday off the exchange counts
// the night for the Monday, as the run's rows do, and the next week opens with it.
//
// The dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

constexpr Stamp first_date = on(2030, 7, 1), last_date = on(2031, 3, 28);  // a Monday and a Friday
constexpr Stamp behind_the_break = on(2031, 2, 3), friday_off = on(2031, 2, 14);

struct Dates {
    Stamp off_from;  // the first date of the break
    bool friday;     // whether that Friday is off, too
    bool trades(Stamp date) const {
        return weekday(date) < 5 && !(off_from <= date && date < behind_the_break)
            && !(friday && date == friday_off);
    }
};
constexpr Dates long_break{on(2031, 1, 23), false}, both{on(2031, 1, 23), true}, whole_week{on(2031, 1, 27), true};

struct Market {
    const char *hours, *zone;
    int ahead;               // of UTC, in minutes
    int evening, night_end;  // in minutes of the date in front of the night
    int opens, closes;       // in minutes of the date
    Stamp at(Stamp date, int minutes) const { return (date * 1440 + minutes - ahead) * 60'000; }
};
constexpr Market markets[]{{"1500-0500,0845-1345", "UTC", 0, 900, 1740, 525, 825},
                           {"1700-0100,0900-1500:23456", "UTC", 0, 1020, 1500, 540, 900},
                           {"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 1740, 525, 825}};
constexpr int cut = 480;  // the midnight of another place, between the night and the day

struct Row {
    Bar bar;
    Stamp date;  // the one for which the exchange counts it
    Stamp ends;  // where its night or its day ends
};
std::vector<Row> rows_of(const Market& market, const Dates& dates) {
    std::vector<Row> rows;
    const auto trade = [&](Stamp on_day, int from, int until, Stamp counts) {
        for (int time = from; time < until; time += 60) {
            const auto k = static_cast<double>(rows.size() + 1);
            rows.push_back({{k, k, k, k, 1, market.at(on_day, time)}, counts, market.at(on_day, until)});
        }
    };
    Stamp before = first_date - 3;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!dates.trades(date)) continue;
        const bool joined = dates.friday && before + 1 == friday_off;
        trade(before, market.evening, market.night_end, joined ? date : before + (weekday(before) == 4 ? 3 : 1));
        trade(date, market.opens, market.closes, date);
        before = date;
    }
    return rows;
}

Stamp period_of(char unit, Stamp date) {
    if (unit == 'D') return date;
    return unit == 'W' ? date - weekday(date) : date - native_calendar::native_civil_date(date).day;
}

// The stamps of a file: where its bars end, where they open by the hours or with their first trade, and the midnight
// of their first date, by the exchange's clock or by UTC.
enum class Stamped { ends, openings, first_trades, midnights, utc_midnights };
constexpr const char* stamp_names[]{"their ends", "their openings", "their first trades", "midnight",
                                    "midnight in UTC"};
Stamp stamp_of(const Market& market, const Row& first, Stamped how) {
    const bool by_day = first.ends == market.at(first.date, market.closes);
    const auto evening = first.date - (weekday(first.date) == 0 ? 3 : 1);
    if (how == Stamped::openings && by_day) return market.at(evening, market.evening);
    if (how == Stamped::midnights) return market.at(first.date, 0);
    return how == Stamped::utc_midnights ? first.date * 86'400'000 : first.bar.timestamp;
}

// The exchange's own bars and, by row, the number of the last row in the bar that holds it.
struct File {
    std::vector<Bar> bars;
    std::vector<std::size_t> last;
};
File on_file(char unit, const std::vector<Row>& rows, const Market& market, Stamped how) {
    File file;
    file.last.resize(rows.size());
    for (std::size_t k = 0; k < rows.size(); ++k) {
        const Row& row = rows[k];
        const bool opens = !k || period_of(unit, rows[k - 1].date) != period_of(unit, row.date);
        if (opens) {
            file.bars.push_back(row.bar);
            file.bars.back().timestamp = stamp_of(market, row, how);
        }
        Bar& bar = file.bars.back();
        bar.high = bar.close = row.bar.close;
        if (how == Stamped::ends) bar.timestamp = row.ends;
        else if (!opens) bar.volume += row.bar.volume;
        for (auto held = k + 1; held-- > 0 && period_of(unit, rows[held].date) == period_of(unit, row.date);)
            file.last[held] = k + 1;
    }
    return file;
}

// The days of a file that the midnight of another place cuts, each with all that trades up to the next one.
enum class Days { whole, cut, none };
constexpr const char* day_names[]{"whole days on file", "days on file that are cut", "no days on file"};
std::vector<Bar> days_cut(const std::vector<Row>& rows, const Market& market) {
    std::vector<Bar> days;
    for (const Row& row : rows) {
        const auto date = (row.bar.timestamp / 60'000 + market.ahead - cut) / 1440;
        if (days.empty() || days.back().timestamp != market.at(date, cut)) {
            days.push_back(row.bar);
            days.back().timestamp = market.at(date, cut);
            continue;
        }
        days.back().high = days.back().close = row.bar.close;
        days.back().volume += row.bar.volume;
    }
    return days;
}

constexpr std::size_t requests = 8;
constexpr char unit_of(std::size_t request) { return request % 2 ? 'M' : 'W'; }
constexpr bool ahead(std::size_t request) { return request % 4 > 1; }
constexpr bool made(std::size_t request) { return request > 3; }

struct Script final : source::PineStrategyHost {
    struct Read {
        std::size_t first, last;  // the rows of the chart bar
        std::array<double, requests> shown;
    };
    std::vector<Read> reads;

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double shown = 0;
        explicit Made(source::PineRuntimeSecurityCursor given) : cursor(std::move(given)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) shown = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !made(i); ++i)
            register_security_eval(static_cast<int>(i), std::string(1, unit_of(i)), input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || ahead(i)) now_[i] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < requests; ++i) {
            if (!made(i)) continue;
            const std::string timeframe(1, unit_of(i));
            const auto handle = service.get_or_create({i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ahead(i), false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        reads.push_back({static_cast<std::size_t>(bar.open), static_cast<std::size_t>(bar.close), now_});
    }

    std::array<double, requests> now_{};
};

bool check(const Market& market, const Dates& dates, const char* chart, Days with, Stamped how) {
    const auto tape = rows_of(market, dates);
    std::vector<Bar> rows;
    for (const Row& row : tape) rows.push_back(row.bar);
    const auto weeks = on_file('W', tape, market, how), months = on_file('M', tape, market, how);
    const auto days = with == Days::cut ? days_cut(tape, market) : on_file('D', tape, market, how).bars;
    const auto name = std::string(market.hours) + " in " + market.zone + ", on " + chart + ", bars stamped at "
        + stamp_names[static_cast<int>(how)] + ", " + day_names[static_cast<int>(with)]
        + (dates.off_from == whole_week.off_from ? ", the break fills a week" : "");
    Script script(market);
    const auto install = [&](const char* timeframe, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    const bool taken = (with == Days::none || install("D", days)) && install("W", weeks.bars)
        && install("M", months.bars);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    if (!taken || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT PLAYED [" << name << "]: " << script.reads.size() << " chart bars and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i) {
        const auto& last = (unit_of(i) == 'W' ? weeks : months).last;
        // The last row of the newest bar that is over with the row `k`. None yet is 0.
        const auto over = [&](std::size_t k) {
            while (k && last[k - 1] != k) --k;
            return k;
        };
        for (const auto& read : script.reads) {
            const auto want = ahead(i) ? last[read.first - 1] : over(read.last);
            if (want == rows.size()) continue;  // the data end with it
            const auto got = read.shown[i];
            if (got == static_cast<double>(want)) continue;
            const auto by_night = [&] {
                const Row& row = tape[want - 1];
                return !ahead(i) && row.ends != market.at(row.date, market.closes)
                    && got == static_cast<double>(over(want - 1));
            };
            if ((how == Stamped::ends || with == Days::whole) && want == read.last && by_night()) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << unit_of(i) << '"' << (ahead(i) ? " with lookahead" : "")
                      << (made(i) ? ", made while it runs," : "") << " on the rows " << read.first << " to "
                      << read.last << ": expected the bar that ends with row " << want << ", got " << got << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const char* const chart : {"60", "1D"})
            for (const Days days : {Days::whole, Days::none})
                ok &= check(market, long_break, chart, days, Stamped::ends);
        for (const Stamped how :
             {Stamped::openings, Stamped::first_trades, Stamped::midnights, Stamped::utc_midnights}) {
            if (how == Stamped::utc_midnights && !market.ahead) continue;  // the same as the one before
            for (const Days days : {Days::whole, Days::cut, Days::none})
                for (const char* const chart : {"60", "240", "1D"}) ok &= check(market, both, chart, days, how);
            for (const Days days : {Days::cut, Days::none}) ok &= check(market, whole_week, "60", days, how);
        }
    }
    return ok ? 0 : 1;
}
