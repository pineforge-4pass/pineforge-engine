// The indicators in the forms that Pine scripts call are saved, loaded and
// played on (saved_and_played_on.hpp).
#include "../src/source/save_ta_lines.hpp"
#include "saved_and_played_on.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <tuple>

namespace {

using namespace saved_test;
namespace source = pineforge::source;
namespace ta = pineforge::ta;

// A length that stands for some bars and then changes, now and then within a bar.
double length_of(const Call& c) { return 3 + (c.bar / 8 + (c.again && c.condition)) % 9; }

// What an indicator takes out of a call.
const auto of_bar = of([](const Call& c) { return std::make_tuple(c.high, c.low, c.value); });
const auto of_value_and_bar = of([](const Call& c) { return std::make_tuple(c.value, c.high, c.low); });
const auto of_volume = of([](const Call& c) { return std::make_tuple(c.value, c.volume); });
const auto of_length = of([](const Call& c) { return std::make_tuple(c.value, length_of(c)); });
const auto of_volume_and_length = of([](const Call& c) { return std::make_tuple(c.value, c.volume, length_of(c)); });
const auto of_bar_and_length = of([](const Call& c) { return std::make_tuple(c.value, c.high, c.low, length_of(c)); });

// By the bars of the chart, in a branch that does not run on every bar.
constexpr auto on_some_bars = [](auto& indicator, const Call& call) {
    const ta::BarContextScope chart(call.bar, 0);
    return call.condition ? pineforge::na<double>() : of_length(indicator, call);
};

// The first call builds the indicator.
template<class Make, class Inputs>
auto built_by(Make make, Inputs inputs) {
    return [make, inputs](auto& indicator, const Call& call) {
        return std::apply(
            [&](const auto&... in) {
                return call.again ? indicator.recompute(make, in...) : indicator.compute(make, in...);
            },
            inputs(call));
    };
}

void built_at_the_first_call() {
    const auto value = [](const Call& c) { return std::make_tuple(c.value); };
    const auto bar = [](const Call& c) { return std::make_tuple(c.high, c.low, c.value); };
    played_on("rsi built late", [] { return source::FirstCallBound<ta::RSI>(); },
              built_by([] { return ta::RSI(14); }, value));
    played_on("bb built late", [] { return source::FirstCallBound<ta::BB>(); },
              built_by([] { return ta::BB(9, 2.0); }, value));
    played_on("sar built late", [] { return source::FirstCallBound<source::PineSar>(); },
              built_by([] { return source::PineSar(0.02, 0.02, 0.2); }, bar));
    played_on("highest built late", [] { return source::FirstCallBound<ta::Highest>(); },
              built_by([] { return 7; }, value));
}

void length_checked_at_the_first_call() {
    const auto of_channel = of([](const Call& c) { return std::make_tuple(c.value, c.high, c.low, c.value); });
    played_on("ema", [] { return source::PineEma(9); }, of_value);
    played_on("tsi", [] { return source::PineTsi(4, 9); }, of_value);
    played_on("macd", [] { return source::PineMacd(3, 8, 4); }, of_value);
    played_on("kc", [] { return source::PineKc(9, 1.5); }, of_channel);
    played_on("kcw", [] { return source::PineKcw(9, 1.5, false); }, of_channel);
    played_on("supertrend", [] { return source::PineFixedSupertrend(1.5, 7); }, of_bar);
    played_on("supertrend that takes its factor", [] { return source::PineSupertrend(); },
              of([](const Call& c) { return std::make_tuple(1.5, 7.0, c.high, c.low, c.value); }));
    played_on("rma", [] { return source::PineFixedRma(9); }, of_value);
    played_on("sma", [] { return source::PineFixedSma(9); }, of_value);
    played_on("sma of the plain form", [] { return source::PineFixedLength<ta::SMA>(9); }, of_value);
    played_on("rsi", [] { return source::PineFixedRsi(9); }, of_value);
    played_on("atr", [] { return source::PineFixedAtr(9); }, of_bar);
    played_on("hma", [] { return source::PineFixedHma(16); }, of_value);
    played_on("vwma", [] { return source::PineFixedVwma(9); }, of_volume);
    played_on("mfi", [] { return source::PineFixedMfi(9); }, of_volume);
    played_on("highest", [] { return source::PineFixedHighest(9); }, of_value);
    played_on("lowest", [] { return source::PineFixedLowest(9); }, of_value);
    played_on("bars to the highest", [] { return source::PineFixedHighestBars(9); }, of_value);
    played_on("bars to the lowest", [] { return source::PineFixedLowestBars(9); }, of_value);
    played_on("range", [] { return source::PineFixedRange(9); }, of_value);
    played_on("stoch", [] { return source::PineFixedStoch(9); }, of_value_and_bar);
    played_on("wpr", [] { return source::PineFixedWpr(9); }, of_value_and_bar);
    played_on("dmi", [] { return source::PineFixedDmi(7, 5); }, of_bar);
    const auto of_percentage = of([](const Call& c) { return std::make_tuple(c.value, 40.0); });
    played_on("linreg", [] { return source::PineFixedLinreg(9); },
              of([](const Call& c) { return std::make_tuple(c.value, 1.0); }));
    played_on("percentrank", [] { return source::PineFixedPercentrank(9); }, of_value);
    played_on("the nearest rank", [] { return source::PineFixedPercentileNearest(9); }, of_percentage);
    played_on("a rank between two", [] { return source::PineFixedPercentileLinear(9); }, of_percentage);
    played_on("math.sum", [] { return source::PineFixedMathSum(9); }, of_value);
    played_on("stdev", [] { return source::PineFixedStdev(9, false); }, of_value);
    played_on("variance", [] { return source::PineFixedVariance(9); }, of_value);
    played_on("alma", [] { return source::PineFixedAlma(9, 0.85, 6.0, true); }, of_value);
}

void answers_of_their_own() {
    played_on("mom", [] { return source::PineMom(9); }, of_value);
    played_on("roc", [] { return source::PineRoc(9); }, of_value);
    played_on("sar", [] { return source::PineSar(0.02, 0.02, 0.2); }, of_bar);
    played_on("rci", [] { return source::PineRci(9); }, of_value);
    played_on("cci", [] { return source::PineCci(9); }, of_value);
    played_on("wvad", [] { return source::PineWvad(); },
              of([](const Call& c) { return std::make_tuple(c.low, c.high, c.low, c.value, c.volume); }));
    played_on("iii", [] { return source::PineIii(); },
              of([](const Call& c) { return std::make_tuple(c.high, c.low, c.value, c.volume); }));
}

void windows_of_a_changing_length() {
    played_on("a history of bars", [] { return source::HeldHistory(); }, [](auto& history, const Call& call) {
        history.write(10 * call.bar, call.value, 500);
        return history.at(history.first_bar());
    });
    played_on("highest, series length", [] { return source::SeriesHighest(); }, of_length);
    played_on("highest on some bars, series length", [] { return source::SeriesHighest(); }, on_some_bars);
    played_on("lowest, series length", [] { return source::SeriesLowest(); }, on_some_bars);
    played_on("bars to the highest, series length", [] { return source::SeriesHighestBars(); }, on_some_bars);
    played_on("bars to the lowest, series length", [] { return source::SeriesLowestBars(); }, of_length);
    played_on("range, series length", [] { return source::SeriesRange(); }, on_some_bars);
    const auto of_pivot = of([](const Call& c) { return std::make_tuple(c.value, length_of(c) / 2, 2.0); });
    played_on("pivothigh, series length", [] { return source::SeriesPivotHigh(); }, of_pivot);
    played_on("pivotlow, series length", [] { return source::SeriesPivotLow(); }, of_pivot);
    played_on("the nearest rank, series length", [] { return source::SeriesPercentileNearestRank(); },
              of([](const Call& c) { return std::make_tuple(c.value, length_of(c), 40.0); }));
    played_on("the nearest rank, its length last", [] { return source::SeriesPercentileNearest(); },
              of([](const Call& c) { return std::make_tuple(c.value, 40.0, length_of(c)); }));
}

void averages_of_a_changing_length() {
    const auto of_band = of([](const Call& c) {
        return std::make_tuple(c.value, c.bar % 50 < 25 ? 2.0 : 1.5, length_of(c));
    });
    played_on("sma, series length", [] { return source::SeriesSma(); }, of_length);
    played_on("wma, series length", [] { return source::SeriesWma(); }, of_length);
    played_on("wma on some bars, series length", [] { return source::SeriesWma(); }, on_some_bars);
    played_on("vwma, series length", [] { return source::SeriesVwma(); }, of_volume_and_length);
    played_on("alma, series length", [] { return source::SeriesAlma(); }, of([](const Call& c) {
        return std::make_tuple(c.value, 0.85, 6.0, c.bar % 50 < 25, length_of(c));
    }));
    played_on("linreg, series length", [] { return source::SeriesLinreg(); },
              of([](const Call& c) { return std::make_tuple(c.value, 1.0, length_of(c)); }));
    played_on("bb, series length", [] { return source::SeriesBb(); }, of_band);
    played_on("bbw, series length", [] { return source::SeriesBbw(); }, of_band);
    played_on("vwap with bands of the day", [] { return source::SeriesVwapBands(); }, of([](const Call& c) {
        return std::make_tuple(c.value, c.volume, std::int64_t{c.bar} * 3600 * 1000, 2.0);
    }));
    played_on("vwap with bands from an anchor", [] { return source::SeriesVwapBands(); },
              of([](const Call& c) { return std::make_tuple(c.value, c.volume, c.condition, 2.0); }));
}

void oscillators_of_a_changing_length() {
    played_on("stoch, series length", [] { return source::SeriesStoch(); }, of_bar_and_length);
    played_on("wpr, series length", [] { return source::SeriesWpr(); }, of_bar_and_length);
    played_on("cci, series length", [] { return source::SeriesCci(); }, of_length);
    played_on("cci on some bars, series length", [] { return source::SeriesCci(); }, on_some_bars);
    played_on("mfi, series length", [] { return source::SeriesMfi(); }, of_volume_and_length);
    played_on("mom, series length", [] { return source::SeriesMom(); }, of_length);
    played_on("mom on some bars, series length", [] { return source::SeriesMom(); }, on_some_bars);
    played_on("change, series length", [] { return source::SeriesChange(); },
              of([](const Call& c) { return std::make_tuple(c.value, static_cast<int>(length_of(c))); }));
    played_on("roc, series length", [] { return source::SeriesRoc(); }, of_length);
    played_on("cmo, series length", [] { return source::SeriesCmo(); }, of_length);
    played_on("cog, series length", [] { return source::SeriesCog(); }, of_length);
    played_on("cog on some bars, series length", [] { return source::SeriesCog(); }, on_some_bars);
    played_on("rising, series length", [] { return source::SeriesRising(); }, of_length);
    played_on("falling, series length", [] { return source::SeriesFalling(); }, of_length);
}

void statistics_of_a_changing_length() {
    const auto of_sample = of([](const Call& c) { return std::make_tuple(c.value, c.bar % 50 < 25, length_of(c)); });
    played_on("math.sum, series length", [] { return source::SeriesMathSum(); }, of_length);
    played_on("stdev, series length", [] { return source::SeriesStdev(); }, of_sample);
    played_on("variance, series length", [] { return source::SeriesVariance(); }, of_sample);
    played_on("dev, series length", [] { return source::SeriesDev(); }, of_length);
    played_on("dev on some bars, series length", [] { return source::SeriesDev(); }, on_some_bars);
    played_on("median, series length", [] { return source::SeriesMedian(); }, of_length);
    played_on("mode, series length", [] { return source::SeriesMode(); },
              of([](const Call& c) { return std::make_tuple(std::floor(c.value), length_of(c)); }));
    played_on("percentrank, series length", [] { return source::SeriesPercentrank(); }, of_length);
    played_on("percentrank on some bars, series length", [] { return source::SeriesPercentrank(); }, on_some_bars);
    played_on("a rank between two, series length", [] { return source::SeriesPercentileLinear(); },
              of([](const Call& c) { return std::make_tuple(c.value, 40.0, length_of(c)); }));
    played_on("correlation, series length", [] { return source::SeriesCorrelation(); }, of([](const Call& c) {
        return std::make_tuple(c.value, (c.high + c.low) / 2, length_of(c));
    }));
}

} // namespace

int main() {
    built_at_the_first_call();
    length_checked_at_the_first_call();
    answers_of_their_own();
    windows_of_a_changing_length();
    averages_of_a_changing_length();
    oscillators_of_a_changing_length();
    statistics_of_a_changing_length();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
