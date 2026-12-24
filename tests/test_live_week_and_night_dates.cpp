#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours with an evening and a day: an evening counts for the next day part that
// trades, also over a weekend or a listed day off. The run over all bars sees that
// day part. A live run has to know it from the evening's first bar on, and says the
// same on every bar: where a day, a week and a month begin and end, the trading date,
// and the requested bars of all three. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute;

// Dates of 2001 as day numbers. 19 and 26 March and 2 April are Mondays, so March
// ends over a weekend. Times are in UTC.
constexpr Stamp march(int day) { return native_calendar::native_civil_days(2001, 3, day); }
constexpr Stamp april(int day) { return native_calendar::native_civil_days(2001, 4, day); }
constexpr Stamp at(Stamp date, int hhmm) { return (date * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute; }

// The first and the last bar of a stretch without a hole.
using Piece = std::pair<Stamp, Stamp>;
using Pieces = std::vector<Piece>;

Piece morning(Stamp date) { return {at(date, 845), at(date, 1330)}; }
Piece evening(Stamp date) { return {at(date, 1500), at(date + 1, 445)}; }

// The day parts of all weekdays from one date to another, with an evening between
// each two of them. The one over a weekend starts `later` days after Friday.
Pieces days(Stamp first, Stamp last, int later = 0) {
    Pieces pieces;
    for (auto date = first; date <= last; ++date) {
        const auto weekday = (date + 4) % 7;  // 0 = Sunday
        if (weekday == 0 || weekday == 6) continue;
        pieces.push_back(morning(date));
        if (date < last) pieces.push_back(evening(weekday == 5 ? date + later : date));
    }
    return pieces;
}

Pieces joined(std::initializer_list<Pieces> parts) {
    Pieces all;
    for (const auto& part : parts) all.insert(all.end(), part.begin(), part.end());
    return all;
}

// The first bar of a live run. The ones before it are history.
struct Start {
    const char* name;
    Stamp time;
};

struct Tape {
    const char* name;
    std::vector<int> off;                          // listed days off
    std::vector<std::pair<int, const char*>> own;  // dates with hours of their own
    Pieces pieces;
    std::vector<Start> starts;
    // Behind a day off the next week and month open with the evening in front of that
    // day: "it opens on the trading date before its own, so behind a day off on the last
    // one that traded" (docs/pages/timeframes.md). So a live run names the end of the week
    // and of the month before that evening comes. Where the next date has hours of its own,
    // or this market leaves that evening out, only the bars tell. Before this first one of
    // them the two values are not compared then.
    Stamp opened = 0;
};

constexpr const char* periods[]{"D", "W", "M"};
constexpr std::size_t period_count = 3;

std::vector<std::string> names() {
    std::vector<std::string> all{"time", "trading date", "average"};
    for (const std::string period : periods)
        for (const char* what : {" is new", " opens", " closes", " bars", " bar's time", " bar's open",
                                 " bar's high", " bar's low", " bar's close", " bar's volume"})
            all.push_back(period + what);
    return all;
}

class Chart final : public source::PineStrategyHost {
public:
    std::vector<std::vector<double>> reads;  // what the script sees at the end of each bar

    Chart() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1500-0500,0845-1345");
        // Requested bars that opened before this start are left out. The first week
        // and March opened before the first bar.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(march(1) - 28, 0)));
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < period_count; ++i)
            register_security_eval(static_cast<int>(i), periods[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        requested_[id] = bar;
        ++counts_[id];
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        std::vector<double> row{static_cast<double>(time),
                                static_cast<double>(pine_time_tradingday_calendar(time)),
                                average_.compute(bar.close, bar.volume, time, tz, hours)};
        for (std::size_t i = 0; i < period_count; ++i) {
            const auto& got = requested_[i];
            const bool is_new = before_ && tf_change(before_, time, periods[i], tz, hours);
            row.insert(row.end(), {
                double(is_new),
                static_cast<double>(pine_time(time, periods[i], "", "", session_timeframe(), tz, hours)),
                static_cast<double>(pine_time_close(time, periods[i], "", "", session_timeframe(), tz, hours)),
                counts_[i], static_cast<double>(got.timestamp), got.open, got.high, got.low, got.close, got.volume});
        }
        before_ = time;
        reads.push_back(std::move(row));
    }

    ta::VWAP average_;
    Bar requested_[period_count]{};
    double counts_[period_count]{};
    Stamp before_ = 0;
};

// Prices that move, so a requested bar shows which bars it holds.
std::vector<Bar> bars_of(const Pieces& pieces) {
    const auto price = [](std::size_t i) { return 100 + static_cast<double>(i * 37 % 101) / 4; };
    std::vector<Bar> bars;
    for (const auto& [first, last] : pieces)
        for (auto time = first; time <= last; time += step) {
            const auto i = bars.size();
            const double open = price(i), close = price(i + 1);
            bars.push_back({open, std::max(open, close) + 0.5, std::min(open, close) - 0.5, close,
                            static_cast<double>(1 + i % 7), time});
        }
    return bars;
}

// All bars at once, or a live run from `start` on. Whether it took the dates and every bar.
bool play(Chart& chart, const Tape& tape, const std::vector<Bar>& bars, const Start* start) {
    bool ok = true;
    for (const int date : tape.off) ok &= chart.add_session_holiday(date);
    for (const auto& [date, hours] : tape.own) ok &= chart.add_session_correction(date, hours);
    if (!start) {
        chart.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        ok = ok && !chart.last_run_status() && chart.last_error().empty();
    } else {
        const auto live = std::find_if(bars.begin(), bars.end(),
                                       [&](const Bar& bar) { return bar.timestamp == start->time; });
        ok = ok && live != bars.begin() && live != bars.end()
            && chart.stream_begin(bars.data(), static_cast<int>(live - bars.begin()), "15", "15");
        for (auto bar = live; ok && bar != bars.end(); ++bar) ok = chart.stream_push_bar(*bar);
        ok = ok && chart.stream_end(false);
    }
    if (ok && chart.reads.size() == bars.size()) return true;
    std::cerr << "FAIL " << tape.name << ", " << (start ? start->name : "all bars at once") << ": expected "
              << bars.size() << " bars without an error, got " << chart.reads.size() << ", '"
              << chart.last_error() << "'\n";
    return false;
}

// Every value that differs is named once, with its first bar.
bool same(const Tape& tape, const Start& start, const Chart& live, const Chart& whole) {
    const auto columns = names();
    bool ok = true;
    for (std::size_t k = 0; k < columns.size(); ++k) {
        const bool later = columns[k] == "W closes" || columns[k] == "M closes";
        std::size_t differing = 0, first = 0;
        for (std::size_t i = 0; i < whole.reads.size(); ++i) {
            const auto& want = whole.reads[i];
            if (live.reads[i][k] == want[k] || (later && want[0] < static_cast<double>(tape.opened))) continue;
            if (!differing++) first = i;
        }
        if (!differing) continue;
        ok = false;
        std::cerr << "FAIL " << tape.name << ", live from " << start.name << ": '" << columns[k] << "' differs on "
                  << differing << " bars, first on bar " << first << " of "
                  << static_cast<Stamp>(whole.reads[first][0]) << ": expected "
                  << std::to_string(whole.reads[first][k]) << " as over all bars, got "
                  << std::to_string(live.reads[first][k]) << '\n';
    }
    return ok;
}

bool check(const Tape& tape) {
    const auto bars = bars_of(tape.pieces);
    Chart whole;
    if (!play(whole, tape, bars, nullptr)) return false;
    // Each tape holds the end of a week and of a month.
    const auto columns = names();
    for (const char* ended : {"W bars", "M bars"}) {
        const auto k = static_cast<std::size_t>(std::find(columns.begin(), columns.end(), ended) - columns.begin());
        if (whole.reads.back()[k] > 0) continue;
        std::cerr << "FAIL " << tape.name << ", all bars at once: expected '" << ended << "' above 0\n";
        return false;
    }
    bool ok = true;
    for (const auto& start : tape.starts) {
        Chart live;
        ok &= play(live, tape, bars, &start) && same(tape, start, live, whole);
    }
    return ok;
}

const std::vector<Tape> tapes{
    {"every evening trades", {}, {}, days(march(19), april(6)),
     {{"the middle of a week, two weekends ahead", at(march(21), 1100)},
      {"a Friday's evening inside a month", at(march(23), 1900)},
      {"the day part of a month's last Friday", at(march(30), 1000)},
      {"the first evening bar of a month's last Friday", at(march(30), 1500)},
      {"the second evening bar of a month's last Friday", at(march(30), 1515)},
      {"the evening of a month's last Friday", at(march(30), 1900)},
      {"the day part after the weekend", at(april(2), 845)}}},
    {"the evening over a weekend is Sunday's", {}, {}, days(march(19), april(6), 2),
     {{"the middle of a week", at(march(28), 1100)},
      {"a Friday's day part", at(march(30), 1000)},
      {"a Sunday's evening", at(april(1), 1900)},
      {"the day part after the weekend", at(april(2), 1000)}}},
    {"Monday off, the evening before it trades, Tuesday has its day part alone", {20010402}, {{20010403, "0845-1345"}},
     joined({days(march(19), march(30)), {evening(march(30))}, days(april(3), april(6))}),
     {{"the middle of the week before", at(march(28), 1100)},
      {"the Friday's day part", at(march(30), 1000)},
      {"the Friday's evening", at(march(30), 1900)}},
     at(march(30), 1500)},
    {"Monday off, its own evening trades", {20010402}, {},
     joined({days(march(19), march(30)), {evening(april(2))}, days(april(3), april(6))}),
     {{"the middle of the week before", at(march(28), 1100)},
      {"the Friday's day part", at(march(30), 1000)},
      {"the first evening bar of the day off", at(april(2), 1500)},
      {"the evening of the day off", at(april(2), 1900)}},
     at(april(2), 1500)},
    {"Monday off, no evening beside it trades", {20010402}, {},
     joined({days(march(19), march(30)), days(april(3), april(6))}),
     {{"the middle of the week before", at(march(28), 1100)},
      {"the Friday's day part", at(march(30), 1000)}},
     at(april(3), 845)},
    {"Friday off, the evening before it trades, Monday has its day part alone", {20010330}, {{20010402, "0845-1345"}},
     joined({days(march(19), march(29)), {evening(march(29))}, days(april(2), april(6))}),
     {{"the middle of that week", at(march(28), 1100)},
      {"the Thursday's day part", at(march(29), 1000)},
      {"the Thursday's evening", at(march(29), 1900)}},
     at(march(29), 1500)},
    {"Friday off, the evening before it trades", {20010330}, {},
     joined({days(march(19), march(29)), {evening(march(29))}, days(april(2), april(6))}),
     {{"the middle of that week", at(march(28), 1100)},
      {"the Thursday's day part", at(march(29), 1000)},
      {"the Thursday's evening", at(march(29), 1900)}}},
    {"Friday off, but it trades, and so do the evenings beside it", {20010330}, {}, days(march(19), april(6)),
     {{"the middle of that week", at(march(28), 1100)},
      {"the Thursday's day part", at(march(29), 1000)},
      {"the Thursday's evening", at(march(29), 1900)},
      {"the day part of the day off", at(march(30), 1000)},
      {"the evening of the day off", at(march(30), 1900)},
      {"the Monday's day part", at(april(2), 1000)}},
     at(march(29), 1500)},
    // The Monday opens its week and April. Their first four bars come ahead of the usual evening, and the
    // requested bars hold them. Before, a live run gave the first one out as a week and a month of its own.
    {"Monday has a night of its own, an hour early on Sunday", {}, {{20010402, "1400-0500,0845-1345"}},
     joined({days(march(19), march(30), 2), {{at(april(1), 1400), at(april(2), 445)}}, days(april(2), april(6))}),
     {{"the middle of the week before", at(march(28), 1100)},
      {"the Friday's day part", at(march(30), 1000)},
      {"the day part after the weekend", at(april(2), 1000)}}},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& tape : tapes) ok &= check(tape);
    return ok ? 0 : 1;
}
