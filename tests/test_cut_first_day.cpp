#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The first price can come in the middle of a day. That day is a bar of a daily chart all the
// same, as a cut hour, week or month is, and a request for days reads it. A holiday behind it
// that was traded and makes one bar with the next day changes nothing there. Rows before the hours
// are in no bar of days. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp at(int date, int hour) {
    return (native_calendar::native_civil_days(2030, 1, date) * 24 + hour) * 3'600'000;
}

// A trading day goes from 17:00 to 16:00 and has two rows. The rows begin in the middle of
// Monday, the 7th, and close at 1, 2, 3 and so on. Tuesday is a holiday with trades.
std::vector<Bar> half_days() {
    std::vector<Bar> rows;
    for (const Stamp open : {at(7, 5), at(7, 17), at(8, 5), at(8, 17), at(9, 5), at(9, 17), at(10, 5)}) {
        const double price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, open});
    }
    return rows;
}

struct Read {
    Stamp open;
    double close, requested;
};
bool operator==(const Read& a, const Read& b) {
    return a.open == b.open && a.close == b.close && a.requested == b.requested;
}

class Chart final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, bar.close, requested_}); }

    double requested_ = 0;
};

enum Told { Nothing, Holidays, AllDays };
constexpr const char* told_names[]{"nobody tells of the holiday", "the holiday is listed", "all days are listed"};

bool tell(Chart& chart, Told told) {
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("1700-1600");
    if (told == Holidays) return chart.add_session_holiday(20300108);
    return told == Nothing
        || chart.set_symbol_calendar({{at(6, 17), at(7, 16)}, {at(7, 17), at(9, 16)}, {at(9, 17), at(10, 16)},
                                      {at(10, 17), at(11, 16)}});
}

std::string text(const std::vector<Read>& reads) {
    std::string out;
    for (const auto& read : reads)
        out += ' ' + std::to_string(read.open) + '=' + std::to_string(read.close) + '/' + std::to_string(read.requested);
    return out.empty() ? " none" : out;
}

bool check(Told told) {
    const auto rows = half_days();
    const Read monday{at(6, 17), 1, 1};
    // The holiday's two rows belong to Wednesday where the run knows of it.
    const auto want = told == Nothing
        ? std::vector<Read>{monday, {at(7, 17), 3, 3}, {at(8, 17), 5, 5}, {at(9, 17), 7, 7}}
        : std::vector<Read>{monday, {at(7, 17), 5, 5}, {at(9, 17), 7, 7}};
    Chart whole, live;
    if (!tell(whole, told) || !tell(live, told)) {
        std::cerr << "NOT COMPARED, " << told_names[told] << ": the list was refused\n";
        return false;
    }
    whole.run(rows.data(), static_cast<int>(rows.size()), "720", "1D");
    bool ok = whole.last_error().empty() && whole.reads == want;
    if (!ok) std::cerr << "FAIL over history, " << told_names[told] << ": expected" << text(want) << ", got"
                       << text(whole.reads) << ", '" << whole.last_error() << "'\n";
    // Live, the first trade of the next day ends Monday at the latest.
    const bool played = live.stream_begin(rows.data(), 1, "720", "1D") && live.stream_push_bar(rows[1])
        && live.stream_end(false);
    if (played && !live.reads.empty() && live.reads.front() == monday) return ok;
    std::cerr << "FAIL live, " << told_names[told] << ": expected first" << text({monday}) << ", got"
              << text(live.reads) << ", '" << live.last_error() << "'\n";
    return false;
}

// New York in January, in minutes from midnight. A stock trades there from 9:30 (570) to 16:00.
constexpr Stamp new_york(int date, int minute) { return at(date, 5) + minute * Stamp{60'000}; }

// Friday the 4th to Wednesday the 9th, closes at 1, 2, 3 and so on. Two rows come before each
// day's hours, at 7:30 and 8:30, and three within them: at 9:30, at 12:30 and the last one.
// Tuesday, the holiday, has no row behind 12:30.
std::vector<Bar> rows_before_the_hours(int width) {
    std::vector<Bar> rows;
    for (const int date : {4, 7, 8, 9})
        for (const int minute : {450, 510, 570, 750, 570 + 389 / width * width}) {
            if (date == 8 && minute > 750) continue;
            const double price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, new_york(date, minute)});
        }
    return rows;
}

class Days final : public source::PineStrategyHost {
public:
    std::vector<Read> reads;

    explicit Days(bool every_tick = false) {
        source::PineStrategyConfig config{};
        config.calc_on_every_history_tick = every_tick;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600:23456");
    }
    bool tell(Told told) {
        if (told == Holidays) return add_session_holiday(20300108);
        const auto days = [](int first, int last) {
            return std::pair<Stamp, Stamp>{new_york(first, 570), new_york(last, 960)};
        };
        return told == Nothing || set_symbol_calendar({days(4, 4), days(7, 7), days(8, 9), days(10, 10)});
    }

private:
    // The last calculation of a bar has its close.
    void on_source_bar(const Bar& bar) override {
        if (reads.empty() || reads.back().open != bar.timestamp) reads.push_back({bar.timestamp, 0, 0});
        reads.back().close = bar.close;
    }
};

bool check_rows_before_the_hours(Told told, int width) {
    const auto rows = rows_before_the_hours(width);
    const auto input = std::to_string(width);
    // expectation corrected: the rows before the hours were in the bar of the day before, Friday's in
    // Thursday's and Monday's in Sunday's -> in none, because a chart of days that is joined from shorter
    // bars holds those inside the hours alone, as a requested day does (docs/pages/mtf.md).
    const auto day = [](int date, double close) { return Read{new_york(date, 570), close, 0}; };
    const std::vector<Read> want[]{
        {day(4, 5), day(7, 10), day(8, 14), day(9, 19)},
        {day(4, 5), day(7, 10), day(8, 19)},
        {day(4, 5), day(7, 10), day(8, 19)},
    };
    bool ok = true;
    for (const bool every_tick : {false, true}) {
        // A run at every tick begins within the hours: with Monday's first trade.
        const std::size_t from = every_tick ? 7 : 0;
        std::vector<Read> bars;
        for (const auto& bar : want[told])
            if (!every_tick || bar.open >= rows[from].timestamp) bars.push_back(bar);
        Days chart(every_tick);
        const bool heard = chart.tell(told);
        chart.run(rows.data() + from, static_cast<int>(rows.size() - from), input, "1D");
        if (heard && chart.last_error().empty() && chart.reads == bars) continue;
        std::cerr << "FAIL " << (every_tick ? "at every tick" : "over history") << " from rows of " << input
                  << " minutes, some before the hours, " << told_names[told] << ": expected" << text(bars)
                  << ", got" << text(chart.reads) << ", '" << chart.last_error() << "'\n";
        ok = false;
    }
    // A live run whose history begins with such rows has the same first bar, which Monday's first trade
    // ends. Two of them alone are no history.
    Days live, early;
    const bool played = live.tell(told) && live.stream_begin(rows.data(), 5, input, "1D")
        && live.stream_push_bar(rows[7]) && live.stream_end(false);
    if (!played || live.reads.empty() || !(live.reads.front() == want[told].front())) {
        std::cerr << "FAIL live from rows of " << input << " minutes, two before the hours, " << told_names[told]
                  << ": expected first" << text({want[told].front()}) << ", got" << text(live.reads) << ", '"
                  << live.last_error() << "'\n";
        ok = false;
    }
    const bool begun = !early.tell(told) || early.stream_begin(rows.data(), 2, input, "1D");
    if (!begun && early.last_error().find("inside the run's hours") != std::string::npos) return ok;
    std::cerr << "FAIL live from two rows of " << input << " minutes before the hours, " << told_names[told]
              << ": expected a refusal that names the hours, got '" << early.last_error() << "'\n";
    return false;
}

// The same rows on a chart of three days. They are counted from 1 January, so the fourth date,
// Friday the 4th, opens such a bar. It holds Monday and Tuesday, too. Where the holiday is listed,
// Tuesday counts for Wednesday, and Friday's bar ends with that day. The rows before the hours are in
// no bar.
bool check_three_days(Told told, int width) {
    const auto rows = rows_before_the_hours(width);
    const auto input = std::to_string(width);
    // expectation corrected: the close was 16, of Wednesday's last row before the hours -> 14, of
    // Tuesday's last row, because the chart's bar holds the rows inside the hours alone.
    const std::vector<Read> want{{new_york(4, 570), told == Holidays ? 19.0 : 14.0, 0}};
    Days chart;
    const bool heard = chart.tell(told);
    chart.run(rows.data(), static_cast<int>(rows.size()), input, "3D");
    bool ok = heard && chart.last_error().empty() && chart.reads == want;
    if (!ok) std::cerr << "FAIL three days over history from rows of " << input << " minutes, " << told_names[told]
                       << ": expected" << text(want) << ", got" << text(chart.reads) << ", '"
                       << chart.last_error() << "'\n";
    // Live, up to Monday's and up to Wednesday's first trade. This one ends Friday's bar where nobody
    // tells of the holiday. Before it the run hears that nothing more has traded on Tuesday.
    for (const int known : {5, 16}) {
        const auto bars = known == 16 && told == Nothing ? want : std::vector<Read>{};
        const Bar& next = rows[known == 16 ? 16 : 7];
        Days live;
        const bool played = live.tell(told) && live.stream_begin(rows.data(), known, input, "3D")
            && live.stream_advance_time(next.timestamp) && live.stream_push_bar(next) && live.stream_end(false);
        if (played && live.reads == bars) continue;
        std::cerr << "FAIL three days live behind " << known << " rows of " << input << " minutes, "
                  << told_names[told] << ": expected" << text(bars) << ", got" << text(live.reads) << ", '"
                  << live.last_error() << "'\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto told : {Nothing, Holidays, AllDays}) {
        ok &= check(told);
        for (const int width : {60, 5}) ok &= check_rows_before_the_hours(told, width);
    }
    for (const auto told : {Nothing, Holidays})
        for (const int width : {60, 5}) ok &= check_three_days(told, width);
    return ok ? 0 : 1;
}
