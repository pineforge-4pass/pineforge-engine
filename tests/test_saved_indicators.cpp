// Every indicator is saved, loaded and played on (saved_and_played_on.hpp).
#include "../src/save_ta_lines.hpp"
#include "saved_and_played_on.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <tuple>

namespace saved_test {

struct WithoutLine {
    int member = 0;
};

} // namespace saved_test

namespace {

using namespace saved_test;
namespace math = pineforge::math;
namespace ta = pineforge::ta;

static_assert(pineforge::save::has_line<ta::RSI>);
static_assert(!pineforge::save::has_line<WithoutLine>);

// The same step by the bars of the chart, for a script that does not ask on every bar.
template<class Step>
auto on_some_bars(Step step) {
    return [step](auto& indicator, const Call& call) {
        const ta::BarContextScope chart(call.bar, 0, call.low);
        using Answer = decltype(step(indicator, call));
        return call.condition ? std::optional<Answer>() : std::optional<Answer>(step(indicator, call));
    };
}
// Values that come again.
constexpr auto of_whole_numbers = [](auto& indicator, Call call) {
    call.value = std::floor(call.value);
    return of_value(indicator, call);
};

// What an indicator takes out of a call.
const auto of_bar = of([](const Call& c) { return std::make_tuple(c.high, c.low, c.value); });
const auto of_value_and_bar = of([](const Call& c) { return std::make_tuple(c.value, c.high, c.low); });
const auto of_volume = of([](const Call& c) { return std::make_tuple(c.value, c.volume); });
const auto of_bar_and_volume = of([](const Call& c) { return std::make_tuple(c.high, c.low, c.value, c.volume); });
const auto of_two = of([](const Call& c) { return std::make_tuple(c.value, (c.high + c.low) / 2); });
const auto of_two_that_meet =
    of([](const Call& c) { return std::make_tuple(std::floor(c.value), std::floor((c.high + c.low) / 2)); });

void windows() {
    played_on("highest", [] { return ta::Highest(7); }, of_value);
    played_on("highest on some bars", [] { return ta::Highest(7); }, on_some_bars(of_value));
    played_on("highest of several pages", [] { return ta::Highest(3000); }, of_value);
    played_on("lowest", [] { return ta::Lowest(7); }, of_value);
    played_on("lowest on some bars", [] { return ta::Lowest(7); }, on_some_bars(of_value));
    played_on("bars to the highest", [] { return ta::HighestBars(7); }, of_value);
    played_on("bars to the highest on some bars", [] { return ta::HighestBars(7); }, on_some_bars(of_value));
    played_on("bars to the lowest", [] { return ta::LowestBars(7); }, of_value);
    played_on("bars to the lowest on some bars", [] { return ta::LowestBars(7); }, on_some_bars(of_value));
    played_on("range", [] { return ta::Range(7); }, of_value);
}

void averages() {
    played_on("sma", [] { return ta::SMA(9); }, of_value);
    played_on("rma", [] { return ta::RMA(9); }, of_value);
    played_on("ema", [] { return ta::EMA(9); }, of_value);
    played_on("ema with a seed", [] { return ta::EMA(9, ta::EmaSeeding::SimpleAverage); }, of_value);
    played_on("wma", [] { return ta::WMA(9); }, of_value);
    played_on("wma on some bars", [] { return ta::WMA(9); }, on_some_bars(of_value));
    played_on("hma", [] { return ta::HMA(16); }, of_value);
    played_on("vwma", [] { return ta::VWMA(9); }, of_volume);
    played_on("alma", [] { return ta::ALMA(9, 0.85, 6.0, true); }, of_value);
    played_on("alma on some bars", [] { return ta::ALMA(9); }, on_some_bars(of_value));
    played_on("swma", [] { return ta::SWMA(); }, of_value);
    played_on("swma on some bars", [] { return ta::SWMA(); }, on_some_bars(of_value));
    const auto of_line = of([](const Call& c) { return std::make_tuple(c.value, 1.0); });
    played_on("linreg", [] { return ta::Linreg(9); }, of_line);
    played_on("linreg on some bars", [] { return ta::Linreg(9); }, on_some_bars(of_line));
}

void crossings_and_changes() {
    played_on("crossover", [] { return ta::Crossover(); }, of_two);
    played_on("crossunder", [] { return ta::Crossunder(); }, of_two);
    played_on("cross", [] { return ta::Cross(); }, of_two_that_meet);
    const auto of_change = of([](const Call& c) { return std::make_tuple(c.value, 12); });
    played_on("change", [] { return ta::Change(20); }, of_change);
    played_on("change on some bars", [] { return ta::Change(20); }, on_some_bars(of_change));
    played_on("mom", [] { return ta::Mom(9); }, of_value);
    played_on("roc", [] { return ta::ROC(9); }, of_value);
    played_on("rising", [] { return ta::Rising(2); }, of_value);
    played_on("falling", [] { return ta::Falling(2); }, of_value);
    played_on("cum", [] { return ta::Cum(); }, of_value);
    played_on("the highest of all", [] { return ta::AllTimeMax(); }, of_value);
    played_on("the lowest of all", [] { return ta::AllTimeMin(); }, of_value);
    played_on("barssince", [] { return ta::BarsSince(); },
              of([](const Call& c) { return std::make_tuple(c.condition); }));
    played_on("valuewhen", [] { return ta::ValueWhen(2); },
              of([](const Call& c) { return std::make_tuple(c.condition, c.value, 2); }));
}

void oscillators() {
    played_on("rsi", [] { return ta::RSI(14); }, of_value);
    played_on("macd", [] { return ta::MACD(3, 8, 4); }, of_value);
    played_on("stoch", [] { return ta::Stoch(9); }, of_value_and_bar);
    played_on("cci", [] { return ta::CCI(9); }, of_value);
    played_on("cci on some bars", [] { return ta::CCI(9); }, on_some_bars(of_value));
    played_on("rci", [] { return ta::RCI(9); }, of_value);
    played_on("rci on some bars", [] { return ta::RCI(9); }, on_some_bars(of_value));
    played_on("mfi", [] { return ta::MFI(9); }, of_volume);
    played_on("cmo", [] { return ta::CMO(9); }, of_value);
    played_on("tsi", [] { return ta::TSI(4, 9); }, of_value);
    played_on("wpr", [] { return ta::WPR(9); }, of_value_and_bar);
    played_on("cog", [] { return ta::COG(9); }, of_value);
    played_on("cog on some bars", [] { return ta::COG(9); }, on_some_bars(of_value));
}

void ranges_and_trends() {
    const auto of_channel = of([](const Call& c) { return std::make_tuple(c.value, c.high, c.low, c.value); });
    played_on("tr", [] { return ta::TR(true); }, of_bar);
    played_on("tr on some bars", [] { return ta::TR(); }, on_some_bars(of_bar));
    played_on("atr", [] { return ta::ATR(9); }, of_bar);
    played_on("atr on some bars", [] { return ta::ATR(9); }, on_some_bars(of_bar));
    played_on("bb", [] { return ta::BB(9, 2.0); }, of_value);
    played_on("bbw", [] { return ta::BBW(9, 2.0); }, of_value);
    played_on("kc", [] { return ta::KC(9, 1.5); }, of_channel);
    played_on("kc without the true range", [] { return ta::KC(9, 1.5, false); }, of_channel);
    played_on("kc on some bars", [] { return ta::KC(9, 1.5); }, on_some_bars(of_channel));
    played_on("kcw", [] { return ta::KCW(9, 1.5); }, of_channel);
    played_on("supertrend", [] { return ta::Supertrend(1.5, 7); }, of_bar);
    played_on("supertrend on some bars", [] { return ta::Supertrend(1.5, 7); }, on_some_bars(of_bar));
    played_on("dmi", [] { return ta::DMI(7, 5); }, of_bar);
    played_on("dmi on some bars", [] { return ta::DMI(7, 5); }, on_some_bars(of_bar));
    played_on("sar", [] { return ta::SAR(0.02, 0.02, 0.2); }, of_bar);
    played_on("pivothigh", [] { return ta::PivotHigh(3, 2); }, of_value);
    played_on("pivothigh on some bars", [] { return ta::PivotHigh(3, 2); }, on_some_bars(of_value));
    played_on("pivotlow", [] { return ta::PivotLow(3, 2); }, of_value);
    played_on("pivot levels", [] { return ta::PivotPointLevels(); }, of([](const Call& c) {
        return std::make_tuple(ta::PivotLevelsType::Classic, c.condition, c.bar % 50 > 25, c.value, c.high, c.low,
                               c.value);
    }));
}

void statistics() {
    const auto of_percentage = of([](const Call& c) { return std::make_tuple(c.value, 40.0); });
    played_on("stdev", [] { return ta::StdDev(9); }, of_value);
    played_on("stdev of a sample", [] { return ta::StdDev(9, false); }, of_value);
    played_on("variance", [] { return ta::Variance(9); }, of_value);
    played_on("dev", [] { return ta::Dev(9); }, of_value);
    played_on("dev on some bars", [] { return ta::Dev(9); }, on_some_bars(of_value));
    played_on("median", [] { return ta::Median(12); }, of_value);
    played_on("median of values that come again", [] { return ta::Median(12); }, of_whole_numbers);
    played_on("mode", [] { return ta::Mode(12); }, of_whole_numbers);
    played_on("correlation", [] { return ta::Correlation(9); }, of_two);
    played_on("percentrank", [] { return ta::PercentRank(9); }, of_value);
    played_on("percentrank on some bars", [] { return ta::PercentRank(9); }, on_some_bars(of_value));
    played_on("the nearest rank", [] { return ta::PercentileNearestRank(9); }, of_percentage);
    played_on("a rank between two", [] { return ta::PercentileLinearInterpolation(9); }, of_percentage);
}

void volume() {
    const auto of_time = of([](const Call& c) {
        return std::make_tuple(c.value, c.volume, std::int64_t{c.bar} * 3600 * 1000);
    });
    const auto of_anchor = of([](const Call& c) { return std::make_tuple(c.value, c.volume, c.condition); });
    played_on("obv", [] { return ta::OBV(); }, of_volume);
    played_on("accdist", [] { return ta::AccDist(); }, of_bar_and_volume);
    played_on("nvi", [] { return ta::NVI(); }, of_volume);
    played_on("pvi", [] { return ta::PVI(); }, of_volume);
    played_on("pvt", [] { return ta::PVT(); }, of_volume);
    played_on("wad", [] { return ta::WAD(); }, of_bar);
    played_on("iii", [] { return ta::III(); }, of_bar_and_volume);
    played_on("vwap", [] { return ta::VWAP(); }, of_time);
    played_on("vwap with bands", [] { return ta::VWAPBands(2.0); }, of_time);
    played_on("vwap from an anchor", [] { return ta::AnchoredVWAP(); }, of_anchor);
    played_on("vwap with bands from an anchor", [] { return ta::AnchoredVWAPBands(2.0); }, of_anchor);
}

void sums_and_random_numbers() {
    played_on("math.sum", [] { return math::Sum(9); }, of_value);
    played_on("math.random", [] { return math::RandomStream(); }, [](auto& stream, const Call& call) {
        return stream.draw(0.0, 1.0, call.bar % 20);
    });
}

void refusals() {
    ta::RSI rsi(5);
    for (const auto& call : calls(30)) of_value(rsi, call);
    const auto whole = bytes_of(rsi);
    for (std::size_t size = 0; size < whole.size(); ++size) {
        ta::RSI other(5);
        expect(refuses(whole.substr(0, size), other),
               "a state cut short after " + std::to_string(size) + " bytes is loaded");
    }
    ta::RSI other(5);
    expect(refuses(whole + '\0', other), "a state with a byte too many is loaded");

    std::string reason;
    try {
        bytes_of(WithoutLine{});
    } catch (const pineforge::save::Refused& refused) {
        reason = refused.what();
    }
    expect(reason.find("WithoutLine") != std::string::npos,
           "a type without a line is not refused by its name: \"" + reason + "\"");
}

} // namespace

int main() {
    windows();
    averages();
    crossings_and_changes();
    oscillators();
    ranges_and_trends();
    statistics();
    volume();
    sums_and_random_numbers();
    refusals();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
