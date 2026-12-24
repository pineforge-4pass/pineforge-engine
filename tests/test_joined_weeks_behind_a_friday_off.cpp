#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A run can join a chart of two weeks or two months from bars that are stamped where each week or month ends, told by
// a list of all trading days. Where a night stands apart from the day, a trading day begins on the evening of the last
// date before it that trades: a Monday behind a Friday off on Thursday's evening. By the usual hours that evening lies
// in the week before, and the run counts its chart bars by these. Each week and month stays in its own chart bar all
// the same, also with an auxiliary feed of days beside them. And a request for the chart's own timeframe "gives the
// chart's own bars: over history each chart bar reads itself" (docs/pages/mtf.md).
//
// The dates and the prices are made up. The weeks count from the year's first Monday and the months from January, both
// from 1 on, and each trades at its number. So a chart bar opens at the number of its first one and closes at that of
// its second one.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp friday_off = on(2, 28);  // the last date of two weeks and of two months
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5 && date != friday_off; }  // Monday is 0 there

// The night opens at 15:00 and the day closes at 13:45, on a clock eight hours ahead of UTC.
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 - 480 + minutes) * 60'000; }
constexpr Stamp closing(Stamp date) { return at(date, 825); }
constexpr Stamp opening(Stamp date) {
    do --date; while (!trades(date));
    return at(date, 900);
}

struct Chart {
    const char *rows, *joined;
    Stamp first, last;  // of whole chart bars

    int number(Stamp date) const {
        return rows[1] == 'W' ? static_cast<int>((date - first) / 7) + 1
                              : static_cast<int>(native_calendar::native_civil_date(date).month);
    }
};
constexpr Chart charts[]{{"1W", "2W", on(1, 6), on(6, 20)}, {"1M", "2M", on(1, 1), on(6, 30)}};

using Prices = std::pair<double, double>;  // open and close

struct Script final : source::PineStrategyHost {
    std::vector<Prices> bars, requested;  // by chart bar

    explicit Script(const char* chart) : chart_(chart) {
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session("1500-0500,0845-1345");
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, chart_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown_ = {bar.open, bar.close};
    }
    void on_source_bar(const Bar& bar) override {
        bars.emplace_back(bar.open, bar.close);
        requested.push_back(shown_);
    }

    const std::string chart_;
    Prices shown_{};
};

bool check(const Chart& chart, bool beside_days) {
    std::vector<Bar> rows, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = chart.first; date <= chart.last; ++date) {
        if (!trades(date)) continue;
        const double number = chart.number(date);
        if (rows.empty() || rows.back().close != number) rows.push_back({number, number, number, number, 1, 0});
        rows.back().timestamp = closing(date);
        days.push_back({number, number, number, number, 1, opening(date)});
        list.emplace_back(opening(date), closing(date));
    }
    const auto name = std::string("[a chart of ") + chart.joined + " joined from bars of " + chart.rows
        + " at their closes" + (beside_days ? ", an auxiliary feed of days beside it] " : "] ");
    Script script(chart.joined);
    if (script.set_symbol_calendar(list)
        && (!beside_days || script.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D")))
        script.run(rows.data(), static_cast<int>(rows.size()), chart.rows, chart.joined);
    const std::size_t count = rows.size() / 2;
    if (!script.last_error().empty() || script.bars.size() != count) {
        std::cerr << "FAIL " << name << "expected " << count << " chart bars, got " << script.bars.size() << " and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < count; ++bar) {
        const Prices right{2.0 * static_cast<double>(bar) + 1, 2.0 * static_cast<double>(bar) + 2};
        const auto say = [&](const char* what, const Prices& got) {
            if (got == right) return;
            ok = false;
            std::cerr << "FAIL " << name << what << ' ' << bar + 1 << ": expected " << right.first << " to "
                      << right.second << ", got " << got.first << " to " << got.second << '\n';
        };
        say("chart bar", script.bars[bar]);
        say("its own request on chart bar", script.requested[bar]);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Chart& chart : charts)
        for (const bool beside_days : {false, true}) ok &= check(chart, beside_days);
    return ok ? 0 : 1;
}
