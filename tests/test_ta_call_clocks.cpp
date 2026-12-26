// The kernel's indicators at a call site that skips bars: the history of the
// source moves with the bars, what an indicator accumulates moves with the calls.
#include "ta_call_clock_rows.hpp"

namespace {

using namespace ta_call_clocks;
namespace ta = pineforge::ta;

// change takes its length with the call.
struct Change {
    int length;
    ta::Change object{length};
    double compute(double source) { return object.compute(source, length); }
    double recompute(double source) { return object.recompute(source, length); }
    void observe_owned_storage(pineforge::OwnedStorage& out) const noexcept {
        object.observe_owned_storage(out);
    }
};

// linreg takes its offset with the call.
struct Linreg {
    ta::Linreg object{5};
    double compute(double source) { return object.compute(source, 0.0); }
    double recompute(double source) { return object.recompute(source, 0.0); }
    void observe_owned_storage(pineforge::OwnedStorage& out) const noexcept {
        object.observe_owned_storage(out);
    }
};

void held_source() {
    for (int n : {1, 3})
        play("change", [n] { return Change{n}; }, [n](const Site& s) { return change(s, n); });
    play("swma", [] { return ta::SWMA(); }, [](const Site& s) { return swma(s); });
    play("alma", [] { return ta::ALMA(5, 0.85, 6.0); },
         [](const Site& s) { return alma(s, 5, 0.85, 6.0); });
    play("percentrank", [] { return ta::PercentRank(5); },
         [](const Site& s) { return percentrank(s, 5); });

    // Each bar of the gap shows the 3 given before it.
    long_gap("change", Change{3}, 5.0 - 3.0);
    long_gap("swma", ta::SWMA(), (3.0 + 2.0 * 3.0 + 2.0 * 3.0 + 5.0) / 6.0);
    long_gap("percentrank", ta::PercentRank(5), 100.0);
}

// A site first reached on the chart's bar 100 has a rank at once, and the bars
// before that call count for none (recorded on TradingView). Of the four bars
// ahead of the second call one shows a source, and that is at most the 19: 25.
void late_rank() {
    ta::PercentRank rank(4);
    const double sources[] = {12, 19, 5, 8, 16, 3, 14}, ranks[] = {0, 25, 0, 25, 75, 0, 75};
    for (int i = 0; i < 7; ++i) {
        ta::BarContextScope chart(100 + i, 0);
        check("percentrank", "first reached late", "one call", {100 + i, sources[i]},
              rank.compute(sources[i]), ranks[i]);
    }
}

// linreg and rci read places by the bar's number, not the held source.
void rings() {
    const auto line = [](const Site& s) { return linreg(s, 5, 0.0); };
    printed("linreg", line, {47.4, 30.2, 35.6, 52, 69, 41.6, 31.8, 36, 59.2, 27.4, 58.2, 61.6, 56.8, 26.2});
    play("linreg", [] { return Linreg{}; }, line);
    play("rci", [] { return ta::RCI(5); }, [](const Site& s) {
        return s.given() && s.bar() >= 4 ? rci(s, 5) : kMissing;
    });

    // Six places. The far bar's own is the fifth, so the newest five hold 3, 0,
    // 0, 0, 5: a slope of (5 * 20 - 10 * 8) / 50, and the ranks 3, 1, 1, 1, 4.
    long_gap("linreg", Linreg{}, (8.0 - 0.4 * 10.0) / 5.0 + 0.4 * 4.0);
    long_gap("rci", ta::RCI(5), 100.0 * 2.0 / std::sqrt(10.0 * 8.0));
}

void pivots() {
    play("pivothigh", [] { return ta::PivotHigh(2, 2); },
         [](const Site& s) { return pivot(s, 2, 2, true); });
    play("pivotlow", [] { return ta::PivotLow(2, 2); },
         [](const Site& s) { return pivot(s, 2, 2, false); });
}

// The numbers are counted by calls and weighted by bars.
void averages() {
    play("wma", [] { return ta::WMA(5); }, [](const Site& s) { return wma(s, 5); });
    play("hma", [] { return ta::HMA(9); }, [](const Site& s) { return hma(s, 9); });

    long_gap("wma", ta::WMA(2), (3.0 * 1.0 + 5.0 * 2.0) / 3.0);
}

// A mean or a sum by calls, and beside it one that goes over the bars.
void two_clocks() {
    const auto distance = [](const Site& s) { return dev(s, 5); };
    printed("dev", distance, {kMissing, kMissing, 19.8, 9.16, 16.2, 22.84, 14.44, 13.4, 14, 16.56,
                              31.92, 26.88, 14, 26.84});
    play("dev", [] { return ta::Dev(5); }, distance);
    const auto channel = [](const Site& s) { return cci(s, 5); };
    printed("cci", channel, {kMissing, kMissing, 8.754209, 45.123726, 123.45679, -19.848219,
                             -108.033241, -98.507463, 19.047619, -132.045089, 65.580618, 36.706349,
                             87.619048, -95.876801});
    play("cci", [] { return ta::CCI(5); }, channel);
    const auto centre = [](const Site& s) { return cog(s, 5); };
    printed("cog", centre, {kMissing, kMissing, -4.970297, -3.432432, -2.483077, -4.006689,
                            -3.492908, -2.470803, -2.272727, -3.282609, -1.985222, -3.155844,
                            -3.824627, -4.389671});
    play("cog", [] { return ta::COG(5); }, centre);

    // The mean is 4, and both values are 1 from it.
    long_gap("dev", ta::Dev(2), 1.0);
    long_gap("cci", ta::CCI(2), (5.0 - 4.0) / (0.015 * 1.0));
    long_gap("cog", ta::COG(2), -(5.0 * 1.0 + 3.0 * 2.0) / (3.0 + 5.0));
}

// What is averaged moves with the calls, and close[1] is the close one bar back.
void whole_bars() {
    for (const bool first : {true, false})
        play_bars("tr", [first] { return ta::TR(first); },
                  [first](const BarSite& s) { return fields(s.ranges(first).back()); });
    play_bars("atr", [] { return ta::ATR(3); },
              [](const BarSite& s) { return fields(rma(s.ranges(true), 3)); });
    play_bars("kc", [] { return OnClose<ta::KC>{ta::KC(3, 2.0)}; },
              [](const BarSite& s) { return kc(s, 3, 2.0); });
    play_bars("kcw", [] { return OnClose<ta::KCW>{ta::KCW(3, 2.0)}; },
              [](const BarSite& s) { return kcw(s, 3, 2.0); });
    play_bars("dmi", [] { return ta::DMI(3, 2); }, [](const BarSite& s) { return dmi(s, 3, 2); });
    play_bars("supertrend", [] { return ta::Supertrend(2.0, 2); },
              [](const BarSite& s) { return supertrend(s, 2.0, 2); });
}

// A site first reached when the chart has more bars than the period has no
// line and 1, then 0 and -1, in turn until its atr has a value.
void late_supertrend() {
    ta::Supertrend trend(2.0, 4);
    const double lines[] = {kMissing, 0.0, kMissing}, directions[] = {1.0, -1.0, 1.0};
    for (int i = 0; i < 3; ++i) {
        const long long bar = 8 + 3 * i;
        const Quote at = quote(bar);
        ta::BarContextScope chart(bar, 0, quote(bar - 1).close);
        const ta::SupertrendResult got = trend.compute(at.high, at.low, at.close);
        check("supertrend", "first reached late", "the line", {bar, at.close}, got.value, lines[i]);
        check("supertrend", "first reached late", "the direction", {bar, at.close}, got.direction,
              directions[i]);
    }
}

}  // namespace

int main() {
    held_source();
    late_rank();
    rings();
    pivots();
    averages();
    two_clocks();
    whole_bars();
    late_supertrend();
    return result();
}
