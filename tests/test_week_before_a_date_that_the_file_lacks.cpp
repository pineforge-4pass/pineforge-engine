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

// Beside the exchange's own daily bars a requested week has the prices of these days: it closes with the last of them.
// The exchange's file can lack a date that the list of all trading days names. The day on file in front of it closes
// by that list all the same, and stays in its own week and month: the rows of the missing date are not its own. The
// same goes for a day off that trades for the date behind it, where the file has neither of the two.
//
// The k-th row trades at k, and the exchange closes each day a quarter above its last row. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr double quarter = 0.25;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr bool named(Stamp date) { return (date + 3) % 7 < 5; }

// The rows begin on a Monday. What is asked is compared from the third week of January on.
constexpr Stamp begins = on(2029, 12, 3), compared = on(2030, 1, 21), last = on(2030, 2, 22);
constexpr Stamp friday = on(2030, 2, 1), monday = on(2030, 2, 4);  // the first ones of a month and of a pair of weeks
constexpr const char* timeframes[]{"W", "2W", "M"};

// The period that holds a date. Two weeks are counted from the first Monday of each year.
constexpr Stamp period_of(std::size_t timeframe, Stamp date) {
    if (timeframe == 2) return date < on(2030, 1, 1) ? 0 : date < on(2030, 2, 1) ? 1 : 2;
    const Stamp first = date - (date + 3) % 7, of_2030 = on(2030, 1, 7);
    if (timeframe == 0) return first;
    return first >= of_2030 ? (first - of_2030) / 14 : (first - on(2029, 1, 1)) / 14 - 100;
}

struct Market {
    const char *type, *hours;
    int opens, closes;  // in hours of the date; below 0 on the evening before
};
struct File {
    const char* name;
    bool lacks_friday, lacks_monday, joined;  // joined: Friday is off and trades for Monday
};

struct Ask {
    std::size_t timeframe;
    bool ahead, made;  // with lookahead; by the script while it runs, else it is known before
};
std::vector<Ask> every_ask() {
    std::vector<Ask> asks;
    for (const bool made : {false, true})  // those known before come first
        for (std::size_t timeframe = 0; timeframe < std::size(timeframes); ++timeframe)
            for (const bool ahead : {false, true}) asks.push_back({timeframe, ahead, made});
    return asks;
}
const std::vector<Ask> asks = every_ask();

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) shown = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(asks.size(), 0);
    std::vector<std::vector<double>> reads;  // by chart bar

    Script() { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), timeframes[asks[i].timeframe], input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (!asks[i].made) continue;
            const std::string timeframe = timeframes[asks[i].timeframe];
            const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.push_back(shown);
    }
};

struct Day {
    Stamp date;  // that for which its rows count
    bool on_file;
    double close;  // of its last row
};

// The exchange stamps its days at `stamp`, in hours of the date: at their openings, at midnight or inside the hours.
constexpr int inside = 9;
bool check(const Market& market, const File& file, int stamp) {
    std::vector<Bar> rows, official;
    std::vector<std::size_t> day_of_row;
    std::vector<Day> days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = begins; date <= last; ++date) {
        if (!named(date)) continue;
        const Stamp opens = (date * 24 + market.opens) * hour, closes = (date * 24 + market.closes) * hour;
        const bool off = file.joined && date == friday;
        const bool behind_it = file.joined && date == monday;
        if (behind_it) list.emplace_back((friday * 24 + market.opens) * hour, closes);
        else if (!off) list.emplace_back(opens, closes);
        const auto first = static_cast<double>(rows.size() + 1);
        for (Stamp at = opens; at < closes; at += hour) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at});
            day_of_row.push_back(days.size());
        }
        const bool lacks = (file.lacks_friday && date == friday) || (file.lacks_monday && date == monday);
        days.push_back({off ? monday : date, !lacks, rows.back().close});
        const double close = rows.back().close + quarter;
        if (!lacks) official.push_back({first, close, first, close, 1, (date * 24 + stamp) * hour});
    }
    Script script;
    script.set_syminfo_type(market.type);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    const bool ready = script.set_symbol_calendar(list)
        && script.set_native_security_feed("D", official.data(), static_cast<int>(official.size()));
    script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    const std::string name = std::string(file.name) + ", hours " + market.hours + ", stamped at hour "
        + std::to_string(stamp);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars, got "
                  << script.reads.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < asks.size(); ++i) {
        const auto& ask = asks[i];
        const auto period = [&](std::size_t day) { return period_of(ask.timeframe, days[day].date); };
        double over = 0;  // the close of the last period that is over
        for (std::size_t first = 0, behind = 0; first < days.size(); first = behind) {
            double whole = 0;  // that of the period with the days from `first` up to `behind`
            for (behind = first; behind < days.size() && period(behind) == period(first); ++behind)
                if (days[behind].on_file) whole = days[behind].close + quarter;
            const bool ends = behind < days.size();  // else the data can end inside of it
            for (std::size_t row = 0; row < rows.size(); ++row) {
                const auto day = day_of_row[row];
                // On the rows of a date that the file lacks nothing is said here, nor on the last row in front of
                // them: the period can end with that one or go on.
                if (day < first || day >= behind || days[day].date < compared || !days[day].on_file) continue;
                // With lookahead a period shows from the stamp of its first bar on, where that lies inside the hours.
                const Stamp stamped = (days[day].date * 24 + stamp) * hour;
                if (ask.ahead && stamp == inside && rows[row].timestamp < stamped) continue;
                const bool closes = days[day].close == rows[row].close;
                if (closes && day + 1 < behind && !days[day + 1].on_file) continue;
                if (!ends && (ask.ahead || (closes && day + 1 == behind))) continue;
                const double want = ask.ahead || (closes && day + 1 == behind) ? whole : over;
                const double got = script.reads[row][i];
                if (got == want) continue;
                std::cerr << "FAIL [" << name << "] \"" << timeframes[ask.timeframe] << '"'
                          << (ask.ahead ? " with lookahead" : "") << (ask.made ? ", made while it runs" : "")
                          << ", on row " << row + 1 << " of " << rows.size() << ": expected " << want << ", got "
                          << got << '\n';
                ok = false;
                break;  // the first one of a period says it
            }
            over = whole;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : {Market{"stock", "0600-1800:23456", 6, 18}, Market{"futures", "1700-1600", -7, 16}})
        for (const File& file : {File{"the file has every date", false, false, false},
                                 File{"the file lacks a Monday", false, true, false},
                                 File{"the file lacks the first of a month", true, false, false},
                                 File{"the file lacks a day off and the date for which it trades", true, true, true}})
            for (const int stamp : {market.opens, 0, inside}) ok &= check(market, file, stamp);
    return ok ? 0 : 1;
}
