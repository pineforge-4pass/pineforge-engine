#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A request of the chart's own timeframe "gives the chart's own bars: over history each chart bar reads itself"
// (docs/pages/mtf.md). So it is on a chart of months or quarters, also with the exchange's official days beside it
// (strategy_set_native_security_feed). These make the months of a request on a shorter chart, but none of the chart's
// own, not even the last one of the file, behind which no bar shows that it is over.
//
// The dates and the prices are made up: the weekdays count from 1 on, and an official day closes half a point higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// A whole year from a Monday on, so that both charts end with their last bar's own last day.
constexpr Stamp first = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp last = native_calendar::native_civil_days(2029, 12, 31);

struct Market {
    const char *hours, *type;
    int opens;  // in minutes from midnight of the date, five hours behind UTC
    Stamp opening(Stamp date) const { return (date * 1440 + 300 + opens) * 60'000; }
};
constexpr Market markets[]{{"0930-1600", "stock", 570}, {"1800-1700", "futures", -360}};

struct Script final : source::PineStrategyHost {
    std::vector<std::array<double, 4>> looks;  // by chart bar: open and close, with lookahead and without it

    Script(const Market& market, const char* timeframe) : asked_(timeframe) {
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(market.hours);
        set_syminfo_type(market.type);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const bool ahead : {true, false}) register_security_eval(ahead ? 0 : 1, asked_, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete && id == 1) return;
        known_[static_cast<std::size_t>(2 * id)] = bar.open;
        known_[static_cast<std::size_t>(2 * id + 1)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back(known_); }

    const std::string asked_;
    std::array<double, 4> known_{};
};

bool reads_itself(const Market& market, const char* chart, int months, const char* asked) {
    std::vector<Bar> bars, days;
    int held = -1;
    double number = 0;
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4) continue;
        ++number;
        days.push_back({number, number + 0.5, number, number + 0.5, 1, market.opening(date)});
        const int bar = (native_calendar::native_civil_date(date).month - 1) / months;
        if (bar != held) bars.push_back({number, number, number, number, 1, market.opening(date)});
        bars.back().high = bars.back().close = number;
        held = bar;
    }
    Script script(market, asked);
    if (script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size())))
        script.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    const auto name = std::string(market.hours) + ", a chart of " + chart + " beside the exchange's days";
    if (!script.last_error().empty() || script.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar)
        for (const std::size_t at : {std::size_t{0}, std::size_t{2}}) {
            const double open = script.looks[bar][at], close = script.looks[bar][at + 1];
            if (open == bars[bar].open && close == bars[bar].close) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked << '"' << (at ? "" : " with lookahead") << " on bar "
                      << bar + 1 << " of " << bars.size() << ": expected " << bars[bar].open << " to "
                      << bars[bar].close << ", got " << open << " to " << close << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        ok &= reads_itself(market, "1M", 1, "M");
        ok &= reads_itself(market, "3M", 3, "3M");
    }
    return ok ? 0 : 1;
}
