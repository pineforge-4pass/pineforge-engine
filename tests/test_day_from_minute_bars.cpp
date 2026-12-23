// A holiday with trades and the following session make one daily bar,
// but they are still two bars on a chart in minutes.
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp at(int date, int hour) {
    return (native_calendar::native_civil_days(2030, 1, date) * 24 + hour) * 3'600'000;
}

// Tuesday, January 8 is a holiday. Its session starts on Monday evening.
const std::vector<Bar> minutes{
    {100, 107, 98, 105, 10, at(6, 17)},
    {110, 125, 108, 119, 12, at(7, 17)},
    {117, 121, 101, 103, 21, at(8, 17)},
    {104, 107, 99, 106, 14, at(9, 17)},
    {108, 114, 107, 111, 11, at(10, 17)},
};
// Wednesday opens with Tuesday's first trade. It takes the high of the
// first session, the low and close of the second and both volumes.
const std::vector<Bar> days{
    minutes[0], {110, 125, 101, 103, 33, at(7, 17)}, minutes[3], minutes[4],
};
constexpr Stamp closes[]{at(7, 16), at(9, 16), at(10, 16), at(11, 16)};

struct Reading {
    Bar bar, requested;
    Stamp until;
    int index, last;
};

struct Host final : source::PineStrategyHost {
    std::vector<Reading> rows;
    Bar requested{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        // An empty timeframe asks for the chart's bars, not its inputs.
        register_security_eval(0, "", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested = bar;
    }

    void on_source_bar(const Bar& bar) override {
        rows.push_back({bar, requested, time_close(), pine_bar_index(), pine_last_bar_index()});
        // An order at Monday's close fills at the next chart bar's opening.
        if (pine_bar_index() == 0) strategy_entry("first", true, na<double>(), na<double>(), 1);
    }
};

bool same(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high
        && a.low == b.low && a.close == b.close && a.volume == b.volume;
}

bool read(Host& host, const std::vector<Bar>& input, const char* from, const char* chart,
          const std::vector<Bar>& expected) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("1700-1600");
    if (!host.set_syminfo_string("tickerid", "MADEUP:EVENING") || !host.add_session_holiday(20300108)) {
        std::cerr << "NOT COMPARED: expected the symbol and holiday to be accepted, got a refusal\n";
        return false;
    }
    host.run(input.data(), static_cast<int>(input.size()), from, chart);
    if (host.last_run_status() || !host.last_error().empty() || host.rows.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << from << " to " << chart << ": expected " << expected.size()
                  << " bars without error, got " << host.rows.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& row = host.rows[i];
        if (!same(row.bar, expected[i]) || row.index != static_cast<int>(i)
            || row.last != static_cast<int>(expected.size()) - 1) {
            std::cerr << "FAIL " << from << " to " << chart << ": expected bar " << i << " of "
                      << expected.size() << " at " << expected[i].timestamp << ", volume " << expected[i].volume
                      << "; got bar " << row.index << " of " << row.last + 1 << " at " << row.bar.timestamp
                      << ", volume " << row.bar.volume << '\n';
            return false;
        }
        if (!same(row.requested, row.bar)) {
            std::cerr << "FAIL " << from << " to " << chart << ": expected the chart request at "
                      << row.bar.timestamp << " with volume " << row.bar.volume << ", got "
                      << row.requested.timestamp << " with volume " << row.requested.volume << '\n';
            return false;
        }
    }
    const auto lots = host.native_open_lots(na<double>());
    const auto& next = expected[1];
    if (lots.size() != 1 || lots[0].entry_time_ms != next.timestamp || lots[0].entry_price != next.open
        || lots[0].entry_bar_index != 1 || lots[0].signed_units != 1 || host.closed_trade_count() != 0) {
        std::cerr << "FAIL " << from << " to " << chart << ": expected one unit on bar 1 at "
                  << next.timestamp << " for " << next.open << ", got " << lots.size() << " open lots\n";
        return false;
    }
    return true;
}
}  // namespace

int main() {
    Host supplied, separate, joined;
    if (!read(supplied, days, "1D", "1D", days)
        || !read(separate, minutes, "1440", "1440", minutes)
        || !read(joined, minutes, "1440", "1D", days)) return 1;
    for (std::size_t i = 0; i < days.size(); ++i) {
        if (supplied.rows[i].until != closes[i] || joined.rows[i].until != supplied.rows[i].until) {
            std::cerr << "FAIL time_close on day " << i << ": expected " << closes[i] << ", supplied "
                      << supplied.rows[i].until << ", joined " << joined.rows[i].until << '\n';
            return 1;
        }
    }
    return 0;
}
