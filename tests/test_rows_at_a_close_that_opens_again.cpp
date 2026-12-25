#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can stamp its daily bars at the close in front of their day. Where hours in one stretch open again on
// the same date, such a bar counts for the session that opens next (docs/pages/mtf.md): the bar stamped on a
// Monday at 17:00 beside 1800-1700 is Tuesday's. So time("D") and time_close are those of that session, and a
// request of a week, a month or several days holds the bars of its own dates: over history and live, written in
// the script and made while it runs, with lookahead and without. So does a chart of weeks or months that the
// run joins from such bars. It is the same where one date closes early and, over history, where the run is told
// all trading days. The dates and the prices are made up: a bar trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2027, month, day); }
// The clock of the market is five hours behind UTC.
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * minute; }

// The 1st of November is a Monday. Pairs and threes of trading dates count from the 1st of January, and one of
// each begins there, too. December begins on a Wednesday. The file stops on a Monday.
constexpr Stamp new_year = on(1, 1), first_date = on(11, 1), last_date = on(12, 20);
constexpr Stamp short_date = on(11, 10);
constexpr int short_close = 780;    // 13:00
constexpr std::size_t known = 15;  // rows that a live run has at its start: three weeks

constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }  // from Monday to Friday
Stamp next(Stamp date) {
    do ++date;
    while (!trades(date));
    return date;
}

struct Market {
    const char *hours, *short_hours;
    int opens, closes;  // in minutes from midnight of the trading date
    Stamp opening(Stamp date) const { return local(date, opens); }
    Stamp closing(Stamp date, bool early) const {
        return local(date, early && date == short_date ? short_close : closes);
    }
    Stamp stamp(Stamp date) const { return local(date - 1, closes); }
};
constexpr Market markets[]{{"1800-1700", "1800-1300", -360, 1020},
                           {"1800-1700:23456", "1800-1300", -360, 1020},
                           {"1700-1600", "1700-1300", -420, 960},
                           {"1900-1800:23456", "1900-1300", -300, 1080}};

enum Told { Nothing, EarlyClose, AllDays };
constexpr const char* told_names[]{"nothing told", "one date closes early", "all trading days listed"};

struct Ask {
    const char* timeframe;
    bool ahead, made;
    std::string name() const {
        return std::string("\"") + timeframe + '"' + (ahead ? " with lookahead" : "") + (made ? ", made" : ", written");
    }
};
std::vector<Ask> requests() {
    std::vector<Ask> asks;
    for (const char* timeframe : {"W", "M", "2D", "3D"})
        for (const bool ahead : {false, true})
            for (const bool made : {false, true}) asks.push_back({timeframe, ahead, made});
    return asks;
}

// The number of the week, of the month, of the pair or of the three that holds a date of the file.
Stamp period(const std::string& timeframe, Stamp date) {
    if (timeframe == "W") return (date + 3) / 7;
    if (timeframe == "M") return native_calendar::native_civil_date(date).month;
    Stamp earlier = 0;
    for (Stamp day = first_date; day < date; ++day) earlier += trades(day);
    return earlier / (timeframe[0] - '0');
}

// The numbers of the first and the last bar that a longer one holds, from 1 on. Zeros stand for none.
struct Held {
    std::size_t first = 0, last = 0;
    Held() = default;
    Held(std::size_t from, std::size_t to) : first(from), last(to) {}
    explicit Held(const Bar& bar) : Held(static_cast<std::size_t>(bar.open), static_cast<std::size_t>(bar.close)) {}
    bool operator!=(const Held& other) const { return first != other.first || last != other.last; }
    std::string text() const { return last ? std::to_string(first) + " to " + std::to_string(last) : "none"; }
};

// What a request shows on the row at this place.
Held expected(const std::vector<Stamp>& dates, const Ask& ask, std::size_t at, bool live) {
    const auto of = [&](Stamp date) { return period(ask.timeframe, date); };
    auto last = at;
    if (ask.ahead) {
        // A live run knows the rows of its start, and then those that have come.
        const auto end = live ? std::max(known, at + 1) : dates.size();
        while (last + 1 < end && of(dates[last + 1]) == of(dates[at])) ++last;
    } else {
        for (; of(next(dates[last])) == of(dates[last]); --last)
            if (last == 0) return {};
    }
    auto first = last;
    while (first > 0 && of(dates[first - 1]) == of(dates[last])) --first;
    return {first + 1, last + 1};
}

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Held held;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) held = Held(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const std::vector<Ask> asks;
    std::vector<Bar> bars;                       // of the chart
    std::vector<std::pair<Stamp, Stamp>> times;  // time("D") and time_close on each
    std::vector<std::vector<Held>> reads;        // of each request on each

    Script(const Market& market, std::vector<Ask> made) : asks(std::move(made)), now_(asks.size()) {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i)
            if (!asks[i].made)
                register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || asks[i].ahead) now_[i] = Held(bar);
    }
    void on_source_bar(const Bar& bar) override {
        bars.push_back(bar);
        times.emplace_back(pine_time(bar.timestamp, "D", "", "", script_tf_, syminfo_.timezone, syminfo_.session),
                           chart_time_close());
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({i + 1, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<Made&>(service.published(handle)).held;
        }
        reads.push_back(now_);
    }

    std::vector<Held> now_;
};

struct File {
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
    explicit File(const Market& market) {
        for (Stamp date = first_date; date <= last_date; ++date) {
            if (!trades(date)) continue;
            dates.push_back(date);
            const auto price = static_cast<double>(dates.size());
            rows.push_back({price, price, price, price, 1, market.stamp(date)});
        }
    }
};

// Runs the file on a chart of this timeframe. False where the run doesn't go through.
bool play(Script& script, const Market& market, const File& file, const std::string& chart, Told told, bool live) {
    bool taken = true;
    if (told == EarlyClose) taken = script.add_session_correction(20271110, market.short_hours);
    if (told == AllDays) {
        std::vector<std::pair<Stamp, Stamp>> days;
        for (Stamp date = new_year; date <= on(12, 31); ++date)
            if (trades(date)) days.emplace_back(market.opening(date), market.closing(date, false));
        taken = script.set_symbol_calendar(days);
    }
    if (!taken) return false;
    const auto& rows = file.rows;
    if (!live) {
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
        return !script.last_run_status() && script.last_error().empty();
    }
    taken = script.stream_begin(rows.data(), static_cast<int>(known), "1D", chart);
    for (std::size_t i = known; taken && i < rows.size(); ++i) taken = script.stream_push_bar(rows[i]);
    return taken && script.stream_end();
}

std::string day_of(Stamp date) {
    const auto of = native_calendar::native_civil_date(date);
    return std::to_string(of.month) + '-' + std::to_string(of.day);
}

bool check(const Market& market, Told told, bool live) {
    const File file(market);
    const auto name = std::string(market.hours) + ", " + told_names[told] + (live ? ", live" : ", over history");
    bool ok = true;
    const auto stopped = [&](const std::string& chart, const Script& script) {
        std::cerr << "NOT COMPARED [" << name << ", chart " << chart << "]: expected a run without an error, got "
                  << script.bars.size() << " bars and '" << script.last_error() << "'\n";
        ok = false;
    };

    Script days(market, requests());
    if (!play(days, market, file, "1D", told, live) || days.bars.size() != file.rows.size()) {
        stopped("1D", days);
    } else {
        for (std::size_t bar = 0; bar < file.dates.size(); ++bar) {
            const Stamp date = file.dates[bar], opens = market.opening(date);
            const Stamp closes = market.closing(date, told == EarlyClose);
            const auto [shown, end] = days.times[bar];
            if (shown == opens && end == closes) continue;
            std::cerr << "FAIL [" << name << "] the bar of " << day_of(date) << ": expected time(\"D\") " << opens
                      << " and time_close " << closes << ", got " << shown << " and " << end << '\n';
            ok = false;
            break;
        }
        for (std::size_t i = 0; i < days.asks.size(); ++i)
            for (std::size_t bar = 0; bar < file.dates.size(); ++bar) {
                const auto want = expected(file.dates, days.asks[i], bar, live), got = days.reads[bar][i];
                if (!(got != want)) continue;
                std::cerr << "FAIL [" << name << "] " << days.asks[i].name() << " on the bar of "
                          << day_of(file.dates[bar]) << ": expected the bars " << want.text() << ", got " << got.text()
                          << '\n';
                ok = false;
                break;
            }
    }

    for (const char* const unit : {"W", "M"}) {
        const auto chart = std::string("1") + unit;
        Script joined(market, {});
        if (!play(joined, market, file, chart, told, live)) {
            stopped(chart, joined);
            continue;
        }
        // The last week and the last month of the file aren't over.
        std::vector<Held> whole;
        for (std::size_t first = 0, end = 0; end < file.dates.size(); ++end) {
            if (period(unit, file.dates[end]) == period(unit, file.dates[first])) continue;
            whole.emplace_back(first + 1, end);
            first = end;
        }
        std::string want, got;
        for (const Held& bar : whole)
            want += ' ' + std::to_string(market.opening(file.dates[bar.first - 1])) + '=' + bar.text() + ';';
        for (const Bar& bar : joined.bars) got += ' ' + std::to_string(bar.timestamp) + '=' + Held(bar).text() + ';';
        if (got == want) continue;
        std::cerr << "FAIL [" << name << "] the chart \"" << chart << "\": expected" << want << " got" << got << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const Told told : {Nothing, EarlyClose, AllDays}) ok &= check(market, told, false);
        for (const Told told : {Nothing, EarlyClose}) ok &= check(market, told, true);
    }
    return ok ? 0 : 1;
}
