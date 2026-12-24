#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// Hours can name their days, as 1700-1600:23456 does. Where the list of all trading days leaves a Saturday or a
// Sunday out, too, a file can still have bars on it. "A chart within the day has no day for its bars then:
// time("D") is na on them, and no requested day holds them" (docs/pages/mtf.md). So on these bars and on every
// later one the days are those of the same file without them: with lookahead and without it, for a request known
// before the run and for one made during it, over history and in a live run that begins with these bars, and
// whether the chart's bars came as rows or are joined from shorter ones. The first bar behind them begins the day
// that opened in between. The dates and the prices are made up: a row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// The 27th of January is a Monday. The list goes on behind the rows.
constexpr Stamp first_date = on(1, 27), last_date = on(2, 12), last_listed = on(2, 21), live_from = on(2, 11);
constexpr bool weekday(Stamp date) { return (date - first_date) % 7 < 5; }
constexpr Stamp instant(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }

struct Market {
    const char* hours;
    int opens, closes;  // in minutes from midnight of the trading date
};
constexpr Market markets[]{{"1700-1600:23456", -420, 960}, {"1700-1700:23456", -420, 1020},
                           {"1800-1700:23456", -360, 1020}, {"0930-1600:23456", 570, 960}};

// An hour of trading on a date that has no day.
struct Extra {
    const char* name;
    Stamp date;
    int from;
};
constexpr Extra extras[]{{"Sunday afternoon", on(2, 9), 840}, {"Sunday morning", on(2, 9), 600},
                         {"early on Saturday", on(2, 8), 360}, {"Saturday morning", on(2, 8), 600}};

// The chart counts its hours from the opening, which can lie on the half hour.
constexpr int begins(const Market& market, const Extra& extra) { return extra.from + (market.opens > 0 ? 30 : 0); }

std::vector<Bar> rows_of(const Market& market, int width, const Extra* extra) {
    constexpr double apart = 90'000;  // the price of these rows
    std::vector<Bar> rows;
    double price = 1;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (extra && date == extra->date)
            for (int at = 0; at < 60; at += width)
                rows.push_back({apart, apart, apart, apart, 1, instant(date, begins(market, *extra) + at)});
        if (!weekday(date)) continue;
        for (int at = market.opens; at < market.closes; at += width, ++price)
            rows.push_back({price, price, price, price, 1, instant(date, at)});
    }
    return rows;
}

std::string text(Stamp at) {
    if (is_na(at)) return "na";
    const auto date = native_calendar::native_civil_date(at / minute / 1440);
    const auto of_day = at / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + ' ' + std::to_string(of_day / 60) + ':'
        + (of_day % 60 < 10 ? "0" : "") + std::to_string(of_day % 60);
}

// The newest requested bar that has come, and how many came up to it.
struct Requested {
    Stamp opens = 0;
    double first = 0, last = 0;
    int number = 0;

    void take(const Bar& bar) {
        if (!number || opens != bar.timestamp) ++number;
        opens = bar.timestamp;
        first = bar.open;
        last = bar.close;
    }
    std::string words() const {
        if (!number) return "nothing";
        return text(opens) + ", " + std::to_string(static_cast<long>(first)) + " to "
            + std::to_string(static_cast<long>(last)) + ", number " + std::to_string(number);
    }
};

// What a chart bar shows of its day.
constexpr const char* names[]{"time(\"D\")", "time_close(\"D\")", "timeframe.change(\"D\")", "\"D\"",
                              "\"D\" with lookahead", "\"2D\"", "\"D\" made during the run",
                              "\"D\" made during the run, with lookahead"};
struct Read {
    Stamp at;
    std::vector<std::string> shown;  // in the order of the names
};

struct Script final : source::PineStrategyHost {
    std::vector<Read> reads;

    // A request made during the run reads the chart's bars as they came.
    explicit Script(bool joined) : made_too_(!joined) {
        if (made_too_) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
        register_security_eval(1, "D", input_tf_, true, false);
        register_security_eval(2, "2D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id != 1 && !complete) return;
        known_[id].take(bar);
        if (current_request_delivery(id).eligible) selected_[id] = known_[id];
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const Stamp at = bar.timestamp;
        const bool changes = !reads.empty() && tf_change(reads.back().at, at, "D", zone, hours);
        Read read{at, {text(pine_time(at, "D", "", "", session_timeframe(), zone, hours)),
                       text(pine_time_close(at, "D", "", "", session_timeframe(), zone, hours)),
                       changes ? "true" : "false"}};
        for (int id = 0; id < 3; ++id) {
            const bool selected = current_request_read(id).action == source::PineRequestReadAction::Selected;
            read.shown.push_back((selected ? selected_[id] : known_[id]).words());
        }
        if (made_too_) {
            ask_now(bar);
            for (const Requested& made : made_) read.shown.push_back(made.words());
        }
        reads.push_back(std::move(read));
    }
    void ask_now(const Bar& bar) {
        if (cursors_.empty()) {
            cursors_.reserve(std::size(made_));
            for (const bool ahead : {false, true})
                cursors_.push_back(make_runtime_security_cursor("D", ahead, false, false));
        }
        RuntimeContextEvent event{};
        event.bar = bar;
        event.index = reads.size();
        event.frontier = event.index + 1;
        for (std::size_t i = 0; i < cursors_.size(); ++i)
            cursors_[i].feed(event, [&](const Bar& value, bool) { made_[i].take(value); }, [] {});
    }

    const bool made_too_;
    Requested known_[3], selected_[3], made_[2];
    std::vector<source::PineRuntimeSecurityCursor> cursors_;
};

// Whether the run took all of its rows.
bool play(Script& script, const Market& market, int width, const Extra* extra, bool live) {
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    std::vector<std::pair<Stamp, Stamp>> listed;
    for (Stamp date = first_date; date <= last_listed; ++date)
        if (weekday(date)) listed.emplace_back(instant(date, market.opens), instant(date, market.closes));
    if (!script.set_symbol_calendar(listed)) return false;
    const auto rows = rows_of(market, width, extra);
    const auto input = std::to_string(width);
    if (!live) {
        script.run(rows.data(), static_cast<int>(rows.size()), input, "60");
        return !script.last_run_status() && script.last_error().empty();
    }
    std::size_t next = 0;
    while (rows[next].timestamp < instant(live_from, market.opens)) ++next;
    bool taken = script.stream_begin(rows.data(), static_cast<int>(next), input, "60");
    for (; taken && next < rows.size(); ++next)
        taken = script.stream_advance_time(rows[next].timestamp) && script.stream_push_bar(rows[next]);
    return taken && script.last_error().empty();
}

// Every chart bar of the run with these rows against the run without them.
bool same_days(const std::string& name, Stamp extra, const std::vector<Read>& with, const std::vector<Read>& without) {
    std::vector<std::size_t> wrong(std::size(names));
    std::vector<std::string> first(std::size(names));
    std::size_t place = 0;
    for (const Read& read : with) {
        const bool own = read.at == extra && place > 0;
        if (!own && (place == without.size() || without[place].at != read.at)) {
            std::cerr << "FAIL [" << name << "]: expected the chart bars of the file without these rows and one of "
                      << text(extra) << ", got one of " << text(read.at) << '\n';
            return false;
        }
        Read want = without[own ? place - 1 : place];
        if (own) {
            want.shown[0] = want.shown[1] = "na";
            want.shown[2] = "false";
        } else {
            ++place;
        }
        for (std::size_t n = 0; n < read.shown.size(); ++n)
            if (read.shown[n] != want.shown[n] && !wrong[n]++)
                first[n] = text(read.at) + ": expected " + want.shown[n] + ", got " + read.shown[n];
    }
    bool ok = true;
    for (std::size_t n = 0; n < std::size(names); ++n) {
        if (!wrong[n]) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << names[n] << ": " << wrong[n] << " of " << with.size()
                  << " bars, first on that of " << first[n] << '\n';
    }
    return ok;
}

bool check(const Market& market, int width, bool live) {
    const bool joined = width != 60;
    const auto name = std::string(market.hours) + (joined ? ", joined from " + std::to_string(width) + " minutes" : "")
        + (live ? ", live" : "");
    Script without(joined);
    if (!play(without, market, width, nullptr, live) || without.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run without these rows and no error, got "
                  << without.reads.size() << " bars and '" << without.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const Extra& extra : extras) {
        if (begins(market, extra) < market.opens) continue;  // before the hours of any date
        const auto here = name + ", " + extra.name;
        Script with(joined);
        const bool taken = play(with, market, width, &extra, live);
        if (!taken || with.reads.size() != without.reads.size() + 1) {
            std::cerr << "NOT COMPARED [" << here << "]: expected " << without.reads.size() + 1
                      << " bars and no error, got " << with.reads.size() << " and '" << with.last_error() << "'\n";
            ok = false;
            continue;
        }
        ok &= same_days(here, instant(extra.date, begins(market, extra)), with.reads, without.reads);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int width : {60, 5})
            for (const bool live : {false, true}) ok &= check(market, width, live);
    return ok ? 0 : 1;
}
