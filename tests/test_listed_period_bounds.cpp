#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Requests of several days, weeks and months beside a listed day off or a listed
// short day. A period ends with the last bar of its last day that trades. The run
// over all bars sees that the next bar leaves the period. A live run has to know it
// from the list, on that bar and not on the next one. The period after it opens with
// its first bar, also on the evening before a day off. Both runs say the same on
// every bar. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute;

// Dates as day numbers. Times are in UTC.
constexpr Stamp june(int day) { return native_calendar::native_civil_days(2001, 6, day); }
constexpr Stamp july(int day) { return native_calendar::native_civil_days(2001, 7, day); }
constexpr Stamp december(int day) { return native_calendar::native_civil_days(2001, 12, day); }
constexpr Stamp january(int day) { return native_calendar::native_civil_days(2002, 1, day); }
constexpr Stamp at(Stamp date, int hhmm) { return (date * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute; }

// The first and the last bar of a stretch without a hole.
using Piece = std::pair<Stamp, Stamp>;
using Pieces = std::vector<Piece>;

constexpr char by_day[] = "0930-1600", with_evening[] = "1500-0500,0845-1345";

Piece evening(Stamp date) { return {at(date, 1500), at(date + 1, 445)}; }

// The day parts of all weekdays from one date to another. Hours with an evening have
// one between each two of them, on Friday where a weekend lies between.
Pieces days(const char* hours, Stamp first, Stamp last) {
    const bool evenings = hours == with_evening;
    Pieces pieces;
    for (auto date = first; date <= last; ++date) {
        const auto weekday = (date + 4) % 7;  // 0 = Sunday
        if (weekday == 0 || weekday == 6) continue;
        pieces.push_back(evenings ? Piece{at(date, 845), at(date, 1330)} : Piece{at(date, 930), at(date, 1545)});
        if (evenings && date < last) pieces.push_back(evening(date));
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
    const char* hours;
    std::vector<int> off;                          // listed days off
    std::vector<std::pair<int, const char*>> own;  // dates with hours of their own
    Pieces pieces;
    Stamp last;               // the bar with which every period ends,
    const char* open_period;  // but for this one, if any
    std::vector<Start> starts;
    // Trading that counts for the day after a day off opens the next period. A live run
    // knows that of the evening in front of that day: "it opens on the trading date before
    // its own, so behind a day off on the last one that traded" (docs/pages/timeframes.md).
    // Any other, and that of a next date with hours of its own, only the bars tell. Before
    // this first one of them the end of several days, of weeks and of months is not
    // compared.
    Stamp opened = 0;
};

constexpr const char* periods[]{"D", "2D", "3D", "5D", "2W", "3M"};
constexpr std::size_t period_count = std::size(periods);

std::vector<std::string> names() {
    std::vector<std::string> all{"time"};
    for (const std::string period : periods)
        for (const char* what : {" is new", " opens", " closes", " bars", " bar's time", " bar's open",
                                 " bar's high", " bar's low", " bar's close", " bar's volume"})
            all.push_back(period + what);
    return all;
}

std::size_t column(const std::string& name) {
    const auto all = names();
    return static_cast<std::size_t>(std::find(all.begin(), all.end(), name) - all.begin());
}

class Chart final : public source::PineStrategyHost {
public:
    std::vector<std::vector<double>> reads;  // what the script sees at the end of each bar

    explicit Chart(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        // Requested bars that opened before this start are left out. The first ones
        // opened before the first bar.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(june(1) - 90, 0)));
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
        std::vector<double> row{static_cast<double>(time)};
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
        const bool later = columns[k] != "D closes" && columns[k].find(" closes") != std::string::npos;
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

// The run over all bars ends every period with the bar that the tape names.
bool ends_there(const Tape& tape, const Chart& whole) {
    const auto row = std::find_if(whole.reads.begin(), whole.reads.end(),
        [&](const auto& read) { return read[0] == static_cast<double>(tape.last); });
    bool ok = true;
    for (const std::string period : periods) {
        if (tape.open_period && period == tape.open_period) continue;
        const auto k = column(period + " bars");
        if (row != whole.reads.begin() && row != whole.reads.end() && (*row)[k] == row[-1][k] + 1) continue;
        std::cerr << "FAIL " << tape.name << ", all bars at once: expected a bar of " << period
                  << " that ends with the bar of " << tape.last << ", got none\n";
        ok = false;
    }
    return ok;
}

bool check(const Tape& tape) {
    const auto bars = bars_of(tape.pieces);
    Chart whole(tape.hours);
    if (!play(whole, tape, bars, nullptr)) return false;
    bool ok = ends_there(tape, whole);
    for (const auto& start : tape.starts) {
        Chart live(tape.hours);
        ok &= play(live, tape, bars, &start) && same(tape, start, live, whole);
    }
    return ok;
}

// 29 June 2001 is a Friday, 1 January 2002 a Tuesday. Two weeks end on 1 July and a
// quarter on 30 June. The dates listed as off in January make 28 June the 120th
// trading date of its year, or 29 June, and so the last one of two, three and five.
const std::vector<int> thursday_120{20010101, 20010102, 20010103, 20010104, 20010105,
                                    20010108, 20010109, 20010110, 20010111, 20010629};
const std::vector<int> friday_120{20010101, 20010102, 20010103, 20010104, 20010105,
                                  20010108, 20010109, 20010110, 20010111, 20010112};

const std::vector<Tape> tapes{
    {"Friday off", by_day, thursday_120, {},
     joined({days(by_day, june(18), june(28)), days(by_day, july(2), july(13))}), at(june(28), 1545), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the last day", at(june(28), 1000)},
      {"the last bar", at(june(28), 1545)},
      {"the first bar after the day off", at(july(2), 930)}}},
    {"Friday ends early", by_day, friday_120, {{20010629, "0930-1300"}},
     joined({days(by_day, june(18), june(28)), {{at(june(29), 930), at(june(29), 1245)}},
             days(by_day, july(2), july(13))}),
     at(june(29), 1245), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the short day", at(june(29), 1000)}}},
    {"Thursday ends early and Friday is off", by_day, thursday_120, {{20010628, "0930-1300"}},
     joined({days(by_day, june(18), june(27)), {{at(june(28), 930), at(june(28), 1245)}},
             days(by_day, july(2), july(13))}),
     at(june(28), 1245), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the short day", at(june(28), 1000)}}},
    {"Friday off, but it trades", by_day, thursday_120, {}, days(by_day, june(18), july(13)),
     at(june(28), 1545), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the last day", at(june(28), 1000)},
      {"the day off", at(june(29), 1100)}},
     at(june(29), 930)},
    {"the first day of the year off", by_day, {20020101}, {},
     joined({days(by_day, december(17), december(31)), days(by_day, january(2), january(11))}),
     at(december(31), 1545), "2W",
     {{"the week before", at(december(20), 1100)},
      {"the last day of the year", at(december(31), 1000)}}},

    {"Friday off, the evening before it trades, Monday has its day part alone", with_evening, thursday_120,
     {{20010702, "0845-1345"}},
     joined({days(with_evening, june(18), june(28)), {evening(june(28))}, days(with_evening, july(2), july(13))}),
     at(june(28), 1330), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the last day part", at(june(28), 1000)},
      {"the evening", at(june(28), 1900)}},
     at(june(28), 1500)},
    {"Friday off, its own evening trades", with_evening, thursday_120, {},
     joined({days(with_evening, june(18), june(28)), {evening(june(29))}, days(with_evening, july(2), july(13))}),
     at(june(28), 1330), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the last day part", at(june(28), 1000)},
      {"the evening", at(june(29), 1900)}},
     at(june(29), 1500)},
    // Monday's night, on the Friday before, tells the live run that this market trades it there.
    {"Friday off, the evening before it trades", with_evening, thursday_120, {},
     joined({{evening(june(15))}, days(with_evening, june(18), june(28)), {evening(june(28))},
             days(with_evening, july(2), july(13))}),
     at(june(28), 1330), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the last day part", at(june(28), 1000)},
      {"the evening", at(june(28), 1900)}}},
    {"Friday's day part ends early", with_evening, friday_120, {{20010629, "1500-0500,0845-1200"}},
     joined({days(with_evening, june(18), june(28)),
             {evening(june(28)), {at(june(29), 845), at(june(29), 1145)}, evening(june(29))},
             days(with_evening, july(2), july(13))}),
     at(june(29), 1145), nullptr,
     {{"the week before", at(june(20), 1100)},
      {"the short day part", at(june(29), 1000)}}},
    {"the first day of the year off, the evening before it trades, Wednesday has its day part alone", with_evening,
     {20020101}, {{20020102, "0845-1345"}},
     joined({days(with_evening, december(17), december(31)), {evening(december(31))},
             days(with_evening, january(2), january(11))}),
     at(december(31), 1330), "2W",
     {{"the week before", at(december(20), 1100)},
      {"the last day part of the year", at(december(31), 1000)},
      {"the evening", at(december(31), 1900)}},
     at(december(31), 1500)},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& tape : tapes) ok &= check(tape);
    return ok ? 0 : 1;
}
