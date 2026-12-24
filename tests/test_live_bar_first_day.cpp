#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A bar of days, weeks or months carries the opening of its first day that trades,
// by the hours, the listed days off and the days with hours of their own. The bars
// of a feed have that label. A live run that makes the same bars out of trades gives
// them the same one. So the script reads the times, and dates its trades, as in the
// run over all bars. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

constexpr Stamp at(int year, int month, int date, int hhmm = 930) {
    return (native_calendar::native_civil_days(year, month, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Row {
    const char* name;
    const char *hours, *period;
    std::vector<int> off;       // the days off that the run lists
    std::vector<Stamp> labels;  // one for each bar; the last one only ends the list
    std::pair<int, const char*> own{};  // a date that is listed with hours of its own
    Stamp late = 0;             // how long after the label a live bar's first trade comes
};

// The time, open, high, low, close and volume of each bar.
using Table = std::vector<std::array<double, 6>>;

class Chart final : public source::PineStrategyHost {
public:
    Table reads;

    explicit Chart(const Row& row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
        for (const int date : row.off) add_session_holiday(date);
        if (row.own.second) add_session_correction(row.own.first, row.own.second);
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
        reads.push_back({static_cast<double>(bar.timestamp), bar.open, bar.high, bar.low, bar.close, bar.volume});
        // In and out on every bar.
        if (live_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }
};

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (std::size_t i = 0; i + 1 < row.labels.size(); ++i) {
        const double open = 100 + static_cast<double>(i);
        bars.push_back({open, open + 3, open - 2, open + 1, open + 10, row.labels[i]});
    }
    return bars;
}

// Whether the run took every trade. Each bar has four, the first with the whole volume.
bool play(Chart& live, const Row& row, const std::vector<Bar>& bars, std::size_t known) {
    if (!live.stream_begin(bars.data(), static_cast<int>(known), row.period, row.period)) return false;
    std::uint64_t number = 0;
    for (auto i = known; i < bars.size(); ++i) {
        const auto& bar = bars[i];
        auto time = bar.timestamp + row.late;
        double volume = bar.volume;
        for (const double price : {bar.open, bar.high, bar.low, bar.close}) {
            if (!live.stream_push_tick({time, ++number, price, volume})) return false;
            time += minute;
            volume = 0;
        }
    }
    return live.stream_advance_time(row.labels.back()) && live.stream_end(false);
}

bool check(const Row& row) {
    const auto bars = bars_of(row);
    Table file;
    for (const auto& bar : bars)
        file.push_back({static_cast<double>(bar.timestamp), bar.open, bar.high, bar.low, bar.close, bar.volume});
    Chart whole(row);
    whole.run(bars.data(), static_cast<int>(bars.size()), row.period, row.period);
    if (!whole.last_error().empty() || whole.reads != file || whole.trades().empty()) {
        std::cerr << "FAIL " << row.name << ", all bars at once: expected the bars of the file and a trade, got "
                  << whole.reads.size() << " bars, '" << whole.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t known = 1; known < bars.size(); ++known) {
        Chart live(row);
        const bool played = play(live, row, bars, known);
        // A fill has its own time. On a live bar it comes with the bar's first trade.
        auto trades = whole.trades();
        for (auto& trade : trades)
            for (const std::size_t side : {0, 1})
                if (trade[side] >= static_cast<double>(row.labels[known])) trade[side] += static_cast<double>(row.late);
        if (played && live.reads == file && live.trades() == trades) continue;
        ok = false;
        std::cerr << "FAIL " << row.name << ", trades from bar " << known << " on: ";
        const auto [got, want] = std::mismatch(live.reads.begin(), live.reads.end(), file.begin(), file.end());
        if (got != live.reads.end() && want != file.end())
            std::cerr << "bar " << (want - file.begin()) << " opens at " << static_cast<Stamp>((*got)[0])
                      << ", expected " << static_cast<Stamp>((*want)[0]) << '\n';
        else
            std::cerr << live.reads.size() << " bars and " << live.trades().size() << " trades, expected "
                      << file.size() << " and " << whole.trades().size() << ", '" << live.last_error() << "'\n";
    }
    return ok;
}

constexpr char by_day[] = "0930-1600", from_evening[] = "1800-1700", evening_and_day[] = "1500-0500,0845-1345";

// The 1st, 8th, 15th, 22nd and 29th of January 2001 are Mondays. The 1st of October
// 2000 is a Sunday, and so is the 1st of April 2001.
const std::vector<Row> rows{
    {"a week that begins with a day off", by_day, "W", {20010115},
     {at(2001, 1, 8), at(2001, 1, 16), at(2001, 1, 22), at(2001, 1, 29)}},
    {"a week with an evening before the day off", from_evening, "W", {20010115},
     {at(2001, 1, 7, 1800), at(2001, 1, 15, 1800), at(2001, 1, 21, 1800), at(2001, 1, 28, 1800)}},
    {"a week that begins with trading on its second day off", by_day, "W", {20010115, 20010116},
     {at(2001, 1, 8), at(2001, 1, 16), at(2001, 1, 22), at(2001, 1, 29)}},
    {"a month that begins with a day off", by_day, "M", {20010101},
     {at(2000, 12, 1), at(2001, 1, 2), at(2001, 2, 1), at(2001, 3, 1)}},
    {"a quarter that begins with a day off", by_day, "3M", {20010101},
     {at(2000, 10, 2), at(2001, 1, 2), at(2001, 4, 2), at(2001, 7, 2)}},
    {"three days that begin with a day off", by_day, "3D", {20010110},
     {at(2001, 1, 8), at(2001, 1, 11), at(2001, 1, 15), at(2001, 1, 16)}},
    {"a day that opens late", by_day, "D", {},
     {at(2001, 1, 8), at(2001, 1, 9), at(2001, 1, 10, 1030), at(2001, 1, 11), at(2001, 1, 12)},
     {20010110, "1030-1600"}},
    {"days that begin on the evening before", from_evening, "D", {},
     {at(2001, 1, 7, 1800), at(2001, 1, 8, 1800), at(2001, 1, 9, 1800), at(2001, 1, 10, 1800), at(2001, 1, 11, 1800)}},
    {"a day without its evening", evening_and_day, "D", {},
     {at(2001, 1, 8, 1500), at(2001, 1, 10, 845), at(2001, 1, 10, 1500), at(2001, 1, 11, 1500), at(2001, 1, 12, 1500)},
     {20010110, "0845-1345"}},

    {"a week that begins with trading on a day off", by_day, "W", {20010115},
     {at(2001, 1, 8), at(2001, 1, 15), at(2001, 1, 22), at(2001, 1, 29)}},
    // The page's sentence below: the trading on the 12th belongs to Monday the 15th, and the
    // trading on the 31st to the 1st of February.
    {"a week that begins with trading on Friday, a day off", by_day, "W", {20010112},
     {at(2001, 1, 8), at(2001, 1, 12), at(2001, 1, 22), at(2001, 1, 29)}},
    {"a month that begins with trading on a day off before it", by_day, "M", {20010131},
     {at(2001, 1, 1), at(2001, 1, 31), at(2001, 3, 1), at(2001, 4, 2)}},
    // expectation corrected: a bar for the 10th and one for the 11th -> one bar for both, because
    // docs/pages/timeframes.md says: "Trading on any other date that is off belongs to the next
    // trading date." The bar of the 12th comes behind it.
    {"trading on a day off", by_day, "D", {20010110},
     {at(2001, 1, 8), at(2001, 1, 9), at(2001, 1, 10), at(2001, 1, 12), at(2001, 1, 15)}},
    {"weeks with their first trade on Wednesday", by_day, "W", {},
     {at(2001, 1, 8), at(2001, 1, 15), at(2001, 1, 22), at(2001, 1, 29)}, {}, 2 * 1440 * minute},
    {"a month that begins on a Sunday", by_day, "M", {},
     {at(2001, 3, 1), at(2001, 4, 2), at(2001, 5, 1), at(2001, 6, 1)}},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
