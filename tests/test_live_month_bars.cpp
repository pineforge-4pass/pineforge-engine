#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A live run takes bars of weeks and months as the run over all bars does. A feed
// gives such a bar the opening of its first day with trading, which a holiday moves,
// or a label of its own. A day listed with hours of its own opens with them, and a
// feed that gives its bar the usual opening means that day, too. Every week and every
// month has one bar: a missing one, a second one and one that opens at no day's
// opening are refused. The bars come whole or as single trades. The dates and prices
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp at(int year, int month, int date, int hhmm = 930) {
    return (native_calendar::native_civil_days(year, month, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * 60'000;
}

struct Row {
    const char* name;
    const char *hours, *zone, *input, *chart;
    int off;  // a holiday, or 0: the run goes with and without it on its list
    std::vector<Stamp> labels;
    const char* refused = nullptr;  // what the run says when it doesn't take the last bar
    const char* own = nullptr;      // the hours that the date has instead of a holiday: always listed
};

class Chart final : public source::PineStrategyHost {
public:
    // The time, open, high, low, close, volume and end of each bar.
    std::vector<std::array<double, 7>> reads;

    Chart(const Row& row, bool listed) {
        set_syminfo_timezone(row.zone);
        set_syminfo_session(row.hours);
        if (listed && row.own) add_session_correction(row.off, row.own);
        else if (listed) add_session_holiday(row.off);
    }

    // The two times, the two prices and the quantity of each trade.
    std::vector<std::array<double, 5>> trades() const {
        std::vector<std::array<double, 5>> rows;
        for (int i = 0; i < trade_count(); ++i) {
            const auto trade = get_trade(i);
            rows.push_back({static_cast<double>(trade.entry_time), static_cast<double>(trade.exit_time),
                            trade.entry_price, trade.exit_price, trade.qty});
        }
        return rows;
    }

private:
    void on_source_bar(const Bar& bar) override {
        reads.push_back({static_cast<double>(bar.timestamp), bar.open, bar.high, bar.low, bar.close, bar.volume,
                         static_cast<double>(time_close())});
        // In and out on every bar.
        if (live_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }
};

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (const auto time : row.labels) {
        const double open = 100 + static_cast<double>(bars.size());
        bars.push_back({open, open + 3, open - 2, open + 1, open + 10, time});
    }
    return bars;
}

bool fail(const Row& row, bool listed, std::size_t known, const Chart& chart, const std::string& expected) {
    std::cerr << "FAIL " << row.name << (listed ? ", the holiday listed" : "") << ", live from bar " << known
              << ": expected " << expected << "; got " << chart.reads.size() << " chart bars and "
              << chart.trades().size() << " trades, '" << chart.last_error() << "'\n";
    return false;
}

// The run over all bars gives what the live one has to give.
bool run_whole(Chart& chart, const Row& row, bool listed, const std::vector<Bar>& bars) {
    chart.run(bars.data(), static_cast<int>(bars.size()), row.input, row.chart);
    return (!chart.last_run_status() && chart.last_error().empty() && !chart.reads.empty() && chart.trade_count())
        || fail(row, listed, bars.size(), chart, "bars and trades without an error");
}

bool same(const Row& row, bool listed, std::size_t known, const Chart& live, const Chart& whole) {
    if (live.reads == whole.reads && live.trades() == whole.trades()) return true;
    const auto [got, want] = std::mismatch(live.reads.begin(), live.reads.end(), whole.reads.begin(),
                                           whole.reads.end());
    return fail(row, listed, known, live, "the " + std::to_string(whole.reads.size()) + " chart bars and "
        + std::to_string(whole.trades().size()) + " trades of the run over all bars, the bars equal up to "
        + std::to_string(want - whole.reads.begin()));
}

bool check(const Row& row, bool listed) {
    const auto bars = bars_of(row);
    Chart whole(row, listed);
    bool ok = run_whole(whole, row, listed, bars);
    for (std::size_t known = 1; ok && known < bars.size(); ++known) {
        Chart live(row, listed);
        const bool begun = live.stream_begin(bars.data(), static_cast<int>(known), row.input, row.chart);
        auto taken = begun ? known : 0;
        while (begun && taken < bars.size() && live.stream_push_bar(bars[taken])) ++taken;
        if (row.refused) {
            if (taken + 1 != bars.size() || live.last_error().find(row.refused) == std::string::npos)
                ok = fail(row, listed, known, live, std::string("'") + row.refused + "' on the last bar");
        } else if (taken != bars.size() || !live.stream_end(false)) {
            ok = fail(row, listed, known, live, "every bar taken, not " + std::to_string(taken));
        } else {
            ok = same(row, listed, known, live, whole);
        }
    }
    return ok;
}

// February and March come trade by trade, and the clock goes on to April.
bool check_trades() {
    const Row row{"months made of trades", "0930-1600", "UTC", "M", "M", 0, {at(2000, 12, 1), at(2001, 1, 2)}};
    const std::vector<TradeTick> trades{
        {at(2001, 2, 1), 1, 103, 2},        {at(2001, 2, 13, 1100), 2, 108, 1},
        {at(2001, 2, 20, 1015), 3, 99, 4},  {at(2001, 2, 28, 1559), 4, 104, 1},
        {at(2001, 3, 1), 5, 106, 3},        {at(2001, 3, 9, 1200), 6, 101, 1},
        {at(2001, 3, 27, 1430), 7, 110, 2}, {at(2001, 3, 30, 1559), 8, 107, 1}};
    auto bars = bars_of(row);
    const auto known = bars.size();
    bars.push_back({103, 108, 99, 104, 8, at(2001, 2, 1)});
    bars.push_back({106, 110, 101, 107, 7, at(2001, 3, 1)});
    Chart whole(row, false), live(row, false);
    if (!run_whole(whole, row, false, bars)) return false;
    bool ok = live.stream_begin(bars.data(), static_cast<int>(known), row.input, row.chart);
    for (const auto& trade : trades) ok = ok && live.stream_push_tick(trade);
    ok = ok && live.stream_advance_time(at(2001, 4, 2)) && live.stream_end(false);
    return ok ? same(row, false, known, live, whole) : fail(row, false, known, live, "every trade taken");
}

constexpr char day_hours[] = "0930-1600", named_days[] = "0930-1600:23456", elsewhere[] = "America/New_York";
constexpr char night_first[] = "1900-0745,0830-1320";

// The 1st of January 2001 is a Monday, the 1st of April and of July are Sundays.
const std::vector<Row> rows{
    {"months that all begin with trading", "24x7", "UTC", "M", "M", 0,
     {at(2001, 1, 1, 0), at(2001, 2, 1, 0), at(2001, 3, 1, 0), at(2001, 4, 1, 0), at(2001, 5, 1, 0)}},
    {"a January that begins with a holiday", day_hours, "UTC", "M", "M", 20010101,
     {at(2000, 12, 1), at(2001, 1, 2), at(2001, 2, 1), at(2001, 3, 1), at(2001, 4, 2), at(2001, 5, 1)}},
    {"months labelled at midnight elsewhere", day_hours, elsewhere, "M", "M", 20010101,
     {at(2001, 1, 1, 0), at(2001, 2, 1, 0), at(2001, 3, 1, 0), at(2001, 4, 1, 0), at(2001, 5, 1, 0)}},
    {"quarters made of months", day_hours, "UTC", "M", "3M", 20010101,
     {at(2001, 1, 2), at(2001, 2, 1), at(2001, 3, 1), at(2001, 4, 2), at(2001, 5, 1), at(2001, 6, 1),
      at(2001, 7, 2), at(2001, 8, 1), at(2001, 9, 3)}},
    {"quarters as they come", day_hours, "UTC", "3M", "3M", 20010101,
     {at(2000, 10, 2), at(2001, 1, 2), at(2001, 4, 2), at(2001, 7, 2), at(2001, 10, 1)}},
    {"a week that begins with a holiday", day_hours, "UTC", "W", "W", 20010115,
     {at(2001, 1, 8), at(2001, 1, 16), at(2001, 1, 22), at(2001, 1, 29)}},
    {"weeks labelled at midnight, one begins with a holiday", day_hours, "UTC", "W", "W", 20010115,
     {at(2001, 1, 8, 0), at(2001, 1, 16, 0), at(2001, 1, 22, 0), at(2001, 1, 29, 0)}},
    {"a day that opens late", day_hours, "UTC", "D", "D", 20010110,
     {at(2001, 1, 8), at(2001, 1, 9), at(2001, 1, 10, 1030), at(2001, 1, 11), at(2001, 1, 12)}, nullptr, "1030-1600"},
    {"a day that opens late, labelled with the usual opening", day_hours, "UTC", "D", "D", 20010110,
     {at(2001, 1, 8), at(2001, 1, 9), at(2001, 1, 10), at(2001, 1, 11), at(2001, 1, 12)}, nullptr, "1030-1600"},
    {"the same on hours that name their days", named_days, "UTC", "D", "D", 20010110,
     {at(2001, 1, 8), at(2001, 1, 9), at(2001, 1, 10), at(2001, 1, 11), at(2001, 1, 12)}, nullptr, "1030-1600"},
    {"a day that opens early, labelled with the usual opening", named_days, "UTC", "D", "D", 20010110,
     {at(2001, 1, 8), at(2001, 1, 9), at(2001, 1, 10), at(2001, 1, 11), at(2001, 1, 12)}, nullptr, "0800-1600"},
    {"weeks made of days, a Monday opens late under the usual label", named_days, "UTC", "D", "W", 20010115,
     {at(2001, 1, 8), at(2001, 1, 9), at(2001, 1, 10), at(2001, 1, 11), at(2001, 1, 12),
      at(2001, 1, 15), at(2001, 1, 16), at(2001, 1, 17), at(2001, 1, 18), at(2001, 1, 19),
      at(2001, 1, 22), at(2001, 1, 23), at(2001, 1, 24), at(2001, 1, 25), at(2001, 1, 26)}, nullptr, "1030-1600"},
    {"a day without its evening", "1500-0500,0845-1345", "UTC", "D", "D", 20010110,
     {at(2001, 1, 8, 1500), at(2001, 1, 10, 845), at(2001, 1, 10, 1500), at(2001, 1, 11, 1500)}, nullptr, "0845-1345"},
    // Hours that name no days are open on Friday's evening and on Sunday's. This market trades on
    // Sunday's, so each Monday's bar has that label.
    {"days, each Monday opens on Sunday's evening", night_first, "UTC", "D", "D", 0,
     {at(2001, 1, 4, 1900), at(2001, 1, 7, 1900), at(2001, 1, 8, 1900), at(2001, 1, 9, 1900), at(2001, 1, 10, 1900),
      at(2001, 1, 11, 1900), at(2001, 1, 14, 1900), at(2001, 1, 15, 1900)}},
    {"weeks made of such days", night_first, "UTC", "D", "W", 0,
     {at(2001, 1, 4, 1900), at(2001, 1, 7, 1900), at(2001, 1, 8, 1900), at(2001, 1, 9, 1900), at(2001, 1, 10, 1900),
      at(2001, 1, 11, 1900), at(2001, 1, 14, 1900), at(2001, 1, 15, 1900), at(2001, 1, 16, 1900),
      at(2001, 1, 17, 1900), at(2001, 1, 18, 1900)}},

    {"a month missing", day_hours, "UTC", "M", "M", 20010101, {at(2000, 12, 1), at(2001, 1, 2), at(2001, 3, 1)},
     "off the input grid: the first missing bar opens at 2001-02-01 09:30 (UTC)"},
    {"a month missing, labelled at midnight elsewhere", day_hours, elsewhere, "M", "M", 20010101,
     {at(2001, 1, 1, 0), at(2001, 2, 1, 0), at(2001, 4, 1, 0)},
     "off the input grid: the first missing bar opens at 2001-03-01 09:30 (America/New_York)"},
    {"a second bar of a month", day_hours, "UTC", "M", "M", 20010101,
     {at(2000, 12, 1), at(2001, 1, 2), at(2001, 1, 16)}, "off the input grid"},
    {"a second bar of a week labelled at midnight", day_hours, "UTC", "W", "W", 20010115,
     {at(2001, 1, 8, 0), at(2001, 1, 16, 0), at(2001, 1, 17, 0)}, "off the input grid"},
    {"a month that opens at no day's opening", day_hours, "UTC", "M", "M", 20010101,
     {at(2000, 12, 1), at(2001, 1, 2), at(2001, 2, 1, 931)}, "off the input grid"},
};
}  // namespace

int main() {
    bool ok = check_trades();
    for (const auto& row : rows) {
        if (!row.own) ok &= check(row, false);
        if (row.off) ok &= check(row, true);
    }
    return ok ? 0 : 1;
}
