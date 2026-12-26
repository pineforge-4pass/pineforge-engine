// Days that the exchange's own bars have and the chart has no row of, as while a share is halted.
//
//   d = request.security(syminfo.tickerid, "D", close)
//
// Recorded on TradingView, on a chart of 15 minutes of a share that was halted from one afternoon to the one three
// days later: the first chart bar behind the halt shows the last day before its own, and the `bar_index` of the
// request has counted the days between them. With lookahead that chart bar shows its own day. So each bar of the
// exchange's file is a bar of the request. It comes behind the halt and not before, also in a week and a month, and
// however the script asks. A day that the file lacks, too, stays out. The dates and the prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int opens = 570, closes = 960, last_late = 1200;  // 9:30, 16:00 and 20:00, in minutes from midnight UTC
constexpr int width = 30, whole_day = 1440;
constexpr int days = 50;  // Monday to Friday, from Monday the 3rd of January 2028 on
constexpr Stamp date_of(int day) { return native_calendar::native_civil_days(2028, 1, 3) + day / 5 * 7 + day % 5; }
constexpr Stamp at(int day, int minutes) { return (date_of(day) * 1440 + minutes) * 60'000; }
constexpr double official(int day) { return 5000 + day; }

// The rows end on one day at `halted_at` and go on on a later one at `resumed_at`.
struct Scene {
    const char* name;
    int halted_day, halted_at, resumed_day, resumed_at;
    bool on_file = true;  // the exchange has bars of the days between them
};
constexpr Scene scenes[]{
    {"Tuesday is on file alone", 0, whole_day, 2, 0},
    {"halted from Tuesday 13:30 to Friday 13:30", 1, 810, 4, 810},
    {"halted from Thursday evening over a whole week to a Wednesday", 8, whole_day, 17, 0},
    {"halted for all of February", 19, whole_day, 42, 0},
    {"Tuesday has no bar on file either", 0, whole_day, 2, 0, false},
};
// The hours are 0930-1600, or these are the regular ones of 0400-2000. An early row that they don't hold is in no
// day, and it doesn't make the day before it one that has traded. Where a second feed begins behind the halt, the
// chart bars before it are rows themselves.
enum Kind { usual, early_rows, second_feed, extended };
constexpr const char* kinds[]{"", ", early rows beside the hours", ", a second feed from there on", ", extended"};

constexpr const char* timeframes[]{"D", "W", "M"};
constexpr std::size_t asks = 2 * std::size(timeframes);  // of each one without lookahead and one with it
constexpr const char* ways[]{"", ", made during the run", ", inside of a \"240\""};
constexpr int everything = -1;

// The number of the day, the week or the month that holds a day.
int number(std::size_t timeframe, int day) {
    return timeframe == 0 ? day : timeframe == 1 ? day / 5 : native_calendar::native_civil_date(date_of(day)).month;
}

struct Read {
    Stamp time = 0;
    double close = 0, before = 0;  // 0 where there is none
    int number = -1;
};
bool operator==(const Read& a, const Read& b) {
    return a.time == b.time && a.close == b.close && a.before == b.before && a.number == b.number;
}
std::ostream& operator<<(std::ostream& out, const Read& read) {
    return out << "time " << read.time << ", close " << read.close << ", close[1] " << read.before << ", bar_index "
               << read.number;
}

// The bars that a request has given out so far.
struct Given {
    std::vector<Bar> bars;
    void take(const Bar& bar) {
        if (bars.empty() || bars.back().timestamp != bar.timestamp) bars.push_back(bar);
        else bars.back() = bar;
    }
    Read read() const {
        if (bars.empty()) return {};
        const auto count = bars.size();
        return {bars[count - 1].timestamp, bars[count - 1].close, count > 1 ? bars[count - 2].close : 0,
                static_cast<int>(count) - 1};
    }
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Given given;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) given.take(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

using Reads = std::array<Read, std::size(ways) * asks>;

struct Chart final : source::PineStrategyHost {
    std::vector<Reads> shown;  // by chart bar

    // With one request alone, without lookahead, the run can leave it to the kernel.
    explicit Chart(int alone) : alone_(alone) {
        if (alone_ == everything) runtime_contexts().enable_history();
    }

private:
    const int alone_;
    Reads now_{};
    std::array<Given, asks> given_{};

    Read make(std::size_t place) {
        const auto ask = place % asks;
        const std::string timeframe = timeframes[ask / 2];
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, ask % 2 != 0, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).given.read();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (alone_ != everything) {
            register_security_eval(0, timeframes[alone_ / 2], input_tf_, false, false);
            return;
        }
        for (std::size_t ask = 0; ask < asks; ++ask)
            register_security_eval(static_cast<int>(ask), timeframes[ask / 2], input_tf_, ask % 2 != 0, false);
        register_security_eval(static_cast<int>(asks), "240", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto ask = static_cast<std::size_t>(alone_ == everything ? id : alone_);
        if (ask < asks) {
            if (!complete && ask % 2 == 0) return;
            given_[ask].take(bar);
            now_[ask] = given_[ask].read();
        } else if (complete) {
            for (std::size_t inner = 0; inner < asks; ++inner) now_[2 * asks + inner] = make(2 * asks + inner);
        }
    }
    void on_source_bar(const Bar&) override {
        if (alone_ == everything)
            for (std::size_t ask = 0; ask < asks; ++ask) now_[asks + ask] = make(asks + ask);
        shown.push_back(now_);
    }
};

// With `long_files` the exchange has bars of weeks and of months, and none of days. With `listed` the run lists its
// days off: the Friday ahead of the rows, and no day that lacks rows.
bool check(const Scene& scene, Kind kind, bool long_files, int alone, bool listed) {
    std::vector<int> known;  // the days that the exchange has
    struct Place {
        int day, time;
    };
    std::vector<Place> places;
    std::vector<Bar> rows, finer;
    const int from = kind == early_rows || kind == extended ? opens - 2 * width : opens;
    const int day_end = kind == extended ? last_late : closes;
    for (int day = 0; day < days; ++day) {
        const bool between = day > scene.halted_day && day < scene.resumed_day;
        if (between && !scene.on_file) continue;
        known.push_back(day);
        const double price = 1000 + day;
        for (int time = from; time < day_end && !between; time += width) {
            if ((day == scene.halted_day && time >= scene.halted_at)
                || (day == scene.resumed_day && time < scene.resumed_at)) continue;
            rows.push_back({price, price, price, price, 2, at(day, time)});
            places.push_back({day, time});
            for (const int half : {time, time + width / 2})
                if (day >= scene.resumed_day) finer.push_back({price, price, price, price, 1, at(day, half)});
        }
    }
    // The bars of a timeframe, each with its first and its last day.
    const auto bars_of = [&](std::size_t timeframe) {
        std::vector<std::pair<int, int>> bars;
        for (const int day : known) {
            if (bars.empty() || number(timeframe, bars.back().second) != number(timeframe, day))
                bars.emplace_back(day, day);
            else bars.back().second = day;
        }
        return bars;
    };
    const auto name = std::string(scene.name) + kinds[kind]
        + (long_files ? ", weeks and months on file" : ", days on file")
        + (alone == everything ? "" : ", one request alone") + (listed ? ", a list of days off" : "");
    Chart chart(alone);
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(kind == extended ? "0400-2000" : "0930-1600");
    chart.set_syminfo_type("stock");
    bool taken = !listed || chart.add_session_holiday(20271231);
    if (kind == extended)
        taken = taken && chart.set_syminfo_string("session_kind", "extended")
            && chart.set_syminfo_string("regular_hours", "0930-1600");
    if (kind == second_feed)
        taken = taken && chart.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "15");
    for (std::size_t timeframe = 0; timeframe < std::size(timeframes); ++timeframe) {
        if (long_files != (timeframe > 0)) continue;
        std::vector<Bar> file;
        for (const auto& [first, last] : bars_of(timeframe))
            file.push_back({1, 9000, 1, official(last), 1, at(first, opens)});
        taken = taken && chart.set_native_security_feed(std::string("1") + timeframes[timeframe], file.data(),
                                                        static_cast<int>(file.size()));
    }
    if (taken) chart.run(rows.data(), static_cast<int>(rows.size()), "30", "30");
    if (!taken || chart.last_run_status() || !chart.last_error().empty() || chart.shown.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected the hours and the files taken and " << rows.size()
                  << " chart bars, got " << taken << ", " << chart.shown.size() << " and '" << chart.last_error()
                  << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t ask = 0; ask < asks; ++ask) {
        const auto timeframe = ask / 2;
        if (alone != everything && ask != static_cast<std::size_t>(alone)) continue;
        if (long_files && timeframe == 0) continue;
        const bool ahead = ask % 2 != 0;
        const auto bars = bars_of(timeframe);
        // A bar is over with the last row of its last weekday. Without a list of days off an early end of a share
        // completes it as well: its "value comes with the day's last bar" (docs/pages/timeframes.md), also on the
        // last one before a halt. "With a list of trading days [...] the list says when a day ends": there the day of
        // the halt comes with the first row behind it, as recorded. With lookahead a bar shows from its opening on.
        // expectation corrected: a week or a month with later days on file, on the last row before the halt: its own
        // last price -> the one before it, because nobody knew the price of those days yet. It "comes behind the halt
        // and not before". A file of weeks alone doesn't tell the days, and its week comes on that row as ever.
        const auto expected = [&](std::size_t row) -> Read {
            const Place& place = places[row];
            const int next = row + 1 < places.size() ? places[row + 1].day : place.day;
            std::optional<std::size_t> last;
            for (std::size_t bar = 0; bar < bars.size(); ++bar) {
                const auto [first, last_on_file] = bars[bar];
                auto end = last_on_file;
                while (number(timeframe, end + 1) == number(timeframe, end)) ++end;
                const bool over = place.day > end
                    || (!listed && place.day >= (long_files ? first : last_on_file) && next > end)
                    || (place.day == end && place.time + width >= day_end);
                const bool open = place.day > first || (place.day == first && place.time >= opens);
                if (ahead ? open : over) last = bar;
            }
            if (!last) return {};
            return {at(bars[*last].first, opens), official(bars[*last].second),
                    *last ? official(bars[*last - 1].second) : 0, static_cast<int>(*last)};
        };
        for (std::size_t way = 0; way < std::size(ways); ++way) {
            if (way > 0 && (alone != everything || (way == 2 && kind != usual))) continue;
            Read inside;  // what the last bar of four hours has read. It ends at 13:30 or at the close.
            for (std::size_t bar = 0; bar < rows.size(); ++bar) {
                const auto now = expected(bar);
                if (places[bar].time + width == 810 || places[bar].time + width >= closes) inside = now;
                // A row that no day has shows nothing of its own. Nor does this say from when on a week or a month
                // shows whose first day has no row.
                if (places[bar].time < opens && (kind == early_rows || (ahead && timeframe > 0))) continue;
                const Read &want = way == 2 ? inside : now, &got = chart.shown[bar][way * asks + ask];
                if (got == want) continue;
                std::cerr << "FAIL " << name << ", \"" << timeframes[timeframe] << '"'
                          << (ahead ? " with lookahead" : "") << ways[way] << ", on chart bar " << bar + 1 << " of "
                          << rows.size() << " at " << rows[bar].timestamp << ": expected " << want << ", got " << got
                          << '\n';
                ok = false;
                break;  // the first one says it
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& scene : scenes)
        for (const bool long_files : {false, true})
            for (const bool listed : {false, true}) {
                for (const auto kind : {usual, early_rows, second_feed, extended})
                    ok &= check(scene, kind, long_files, everything, listed);
                for (const int alone : {0, 2, 4})
                    if (!long_files || alone > 0) ok &= check(scene, usual, long_files, alone, listed);
            }
    return ok ? 0 : 1;
}
