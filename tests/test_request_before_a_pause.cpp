#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Where U joins a night and a day, the hours of a trading date can go back over a
// holiday that trades. A requested bar in front of the pause of that long day ends at
// its full length, too. So it comes with the first chart bar whose own end reaches it,
// in the evening. Only the end of the trading day ends a requested bar early.
// Recorded on TradingView. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Pieces = std::vector<std::pair<Stamp, Stamp>>;

constexpr Stamp minute = 60'000;
constexpr Stamp quarter = 15 * minute;

// In January 2030, in UTC. Monday is the 7th.
constexpr Stamp at(int day, int hhmm) {
    return (native_calendar::native_civil_days(2030, 1, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// The quarter of an hour in minutes since the first of January, small enough for a price.
double price(Stamp time) { return static_cast<double>((time - time % quarter - at(1, 0)) / minute); }

// Reads the last trade of each requested bar. Its price names the quarter of an hour.
class Reader final : public source::PineStrategyHost {
public:
    struct ChartBar {
        Stamp time;
        std::vector<double> last;
    };
    std::vector<ChartBar> bars;

    Reader(const char* hours, std::vector<std::string> requests)
        : requests_(std::move(requests)), last_(requests_.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests_.size(); ++i)
            register_security_eval(static_cast<int>(i), requests_[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { last_[id] = bar.close; }
    void on_source_bar(const Bar& bar) override { bars.push_back({bar.timestamp, last_}); }

    std::vector<std::string> requests_;
    std::vector<double> last_;
};

// What the chart bar of `time` shows: the last trade of each requested bar.
struct Row {
    Stamp time;
    std::vector<Stamp> last;
};

// Runs the trading times as rows of `input` and compares the chart bars that `rows` names.
bool same(const std::string& way, Reader& host, bool listed, const Pieces& trading,
          const std::string& input, const std::string& chart, const std::vector<Row>& rows) {
    const Stamp step = std::stoi(input) * minute, width = std::stoi(chart) * minute;
    std::vector<Bar> bars;
    std::size_t chart_bars = 0;
    for (const auto& piece : trading)
        for (auto time = piece.first; time < piece.second; time += step) {
            const double value = price(time);
            bars.push_back({value, value, value, value, 1, time});
            if (time % width == piece.first % width) ++chart_bars;
        }
    host.run(bars.data(), static_cast<int>(bars.size()), input, chart);
    if (!listed || host.last_run_status() || !host.last_error().empty() || host.bars.size() != chart_bars) {
        std::cerr << "NOT COMPARED [" << way << "]: expected " << chart_bars << " chart bars without an error, got "
                  << host.bars.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    auto row = rows.begin();
    for (const auto& bar : host.bars) {
        if (row == rows.end() || bar.time != row->time) continue;
        for (std::size_t i = 0; i < row->last.size(); ++i) {
            const double want = price(row->last[i]);
            if (bar.last[i] == want) continue;
            std::cerr << "FAIL [" << way << "]: on the chart bar of " << bar.time << " request " << i
                      << " expected the last trade " << want << ", got " << bar.last[i] << '\n';
            ok = false;
        }
        ++row;
    }
    if (row == rows.end()) return ok;
    std::cerr << "NOT COMPARED [" << way << "]: no chart bar at " << row->time << '\n';
    return false;
}

// Monday is the holiday. The run gets the long day as Tuesday's own hours or in the list of
// all trading days, and its rows as chart bars of 15 minutes or as finer ones.
bool before_a_pause(bool all_days, bool finer_rows) {
    const Pieces trading{
        {at(4, 1015), at(4, 1431)}, {at(4, 1830), at(5, 316)}, {at(7, 1015), at(7, 1431)},
        {at(7, 1830), at(8, 316)}, {at(8, 1015), at(8, 1431)}, {at(8, 1830), at(9, 316)}};
    // The holiday's bar of 14:30 is the first one of its hour and of its four hours. They end
    // at 15:30 and at 18:30, so the bar of 18:30 shows them. On Tuesday the day ends them.
    const std::vector<Row> rows{
        {at(7, 1415), {at(7, 1415), at(7, 1415), at(7, 1415)}},
        {at(7, 1430), {at(7, 1430), at(7, 1415), at(7, 1415)}},
        {at(7, 1830), {at(7, 1830), at(7, 1430), at(7, 1430)}},
        {at(8, 1415), {at(8, 1415), at(8, 1415), at(8, 1415)}},
        {at(8, 1430), {at(8, 1430), at(8, 1430), at(8, 1430)}},
    };
    Reader host("1830F-0316U1015-1431:23456", {"15", "60", "240"});
    const bool listed = all_days
        ? host.set_symbol_calendar({{at(3, 1830), at(4, 1431)}, {at(4, 1830), at(8, 1431)}, {at(8, 1830), at(9, 1431)}})
        : host.add_session_holiday(20300107)
            && host.add_session_correction(20300108, "1830F4-0316F3U1015F-1431FU1830F-0316U1015-1431");
    return same(std::string(all_days ? "all trading days" : "a holiday and hours of the next date")
                    + (finer_rows ? ", rows of a minute" : ", rows of 15 minutes"),
                host, listed, trading, finer_rows ? "1" : "15", "15", rows);
}

// A usual day that trades up to the next one's opening is no longer day. Its last bar of
// seven hours has three, and comes with the day's last chart bar.
bool up_to_the_next_opening(bool all_days) {
    const Pieces trading{
        {at(6, 1800), at(7, 500)}, {at(7, 600), at(7, 1800)}, {at(7, 1800), at(8, 500)},
        {at(8, 600), at(8, 1800)}, {at(8, 1800), at(9, 500)}};
    const std::vector<Row> rows{
        {at(8, 1600), {at(8, 1400)}}, {at(8, 1700), {at(8, 1700)}}, {at(8, 1800), {at(8, 1700)}}};
    Reader host("1800F-0500U0600-1800:23456", {"420"});
    const bool listed = all_days
        ? host.set_symbol_calendar({{at(6, 1800), at(7, 1800)}, {at(7, 1800), at(8, 1800)}, {at(8, 1800), at(9, 1800)}})
        : host.add_session_correction(20300108, "1800F-0500U0600-1800");
    return same(all_days ? "up to the next opening, all trading days" : "up to the next opening, hours of a date",
                host, listed, trading, "60", "60", rows);
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool all_days : {false, true}) {
        for (const bool finer_rows : {false, true}) ok &= before_a_pause(all_days, finer_rows);
        ok &= up_to_the_next_opening(all_days);
    }
    return ok ? 0 : 1;
}
