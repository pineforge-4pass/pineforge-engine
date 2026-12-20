#include "ta_na_recompute_cases.hpp"

#include <algorithm>
#include <cmath>

using namespace pineforge;

int main() {
    const double gap = na<double>();
    const auto check = [](const char* name, double actual, double expected) {
        ta_na_cases::expect(name, "compute", "result", actual, expected);
    };

    ta::HighestBars after_skip(3);
    for (int bar : {0, 1, 2, 4, 5}) {
        ta::BarContextScope chart(bar, 0);
        after_skip.compute(bar < 4 ? 1 : 5);
    }
    {
        ta::BarContextScope chart(6, 0);
        check("high after skipped call", after_skip.compute(2), 5 - 6);
    }
    ta::HighestBars live(3);
    live.compute(1);
    live.compute(2);
    live.compute(5);
    const double window[] = {2, 5, 5};
    check("live high", live.compute(5), std::max_element(window, window + 3) - (window + 2));
    ta::HighestBars expired(3);
    expired.compute(9);
    expired.compute(5);
    expired.compute(5);
    const double rescanned[] = {5, 5, 2};
    check("expired high", expired.compute(2),
          std::max_element(rescanned, rescanned + 3) - (rescanned + 2));

    ta::Cum total;
    total.compute(7);
    check("cumulative sum", total.compute(gap), 7);
    ta::AllTimeMax high;
    ta::AllTimeMin low;
    high.compute(7);
    low.compute(7);
    check("maximum", high.compute(gap), std::fmax(7.0, gap));
    check("minimum", low.compute(gap), std::fmin(7.0, gap));

    ta::OBV obv;
    obv.compute(10, 3);
    obv.compute(12, gap);
    check("signed volume", obv.compute(11, 2), 2);
    ta::AccDist ad;
    ad.compute(10, 8, 10, gap);
    check("accumulation after missing volume", ad.compute(10, 8, 8, 5), -5);
    check("flat accumulation", ta::AccDist{}.compute(8, 8, 8, 5), 0);

    ta::NVI nvi;
    check("initial negative index", nvi.compute(10, 5), 1);
    nvi.compute(12, gap);
    check("negative index after gap", nvi.compute(11, 3), 1.1);
    ta::NVI down;
    down.compute(0, 5);
    check("negative index return", down.compute(2, 3), 1);
    ta::PVI pvi;
    check("initial positive index", pvi.compute(10, 5), 1);
    pvi.compute(12, gap);
    check("positive index after gap", pvi.compute(11, 7), 1.1);
    ta::PVI up;
    up.compute(0, 5);
    check("positive index return", up.compute(2, 7), 1);

    ta::PVT pvt;
    pvt.compute(10, 5);
    pvt.compute(12, gap);
    check("price volume after gap", pvt.compute(11, 3), 0.3);
    ta::PVT zero;
    zero.compute(0, 5);
    check("price volume return", zero.compute(2, 7), 0);
    ta::WAD wad;
    check("initial gain", wad.compute(10, 6, 8), 0);
    check("up gain without high", wad.compute(gap, 7, 9), gap);
    check("flat distribution", ta::WVAD{}.compute(8, 8, 8, 8, 5), 0);
    check("flat intensity", ta::III{}.compute(8, 8, 8, 5), 0);

    ta::VWAP day, session, day_bands, session_bands;
    day.compute(8, 3, 0);
    session.compute(8, 3, 0, "UTC", "24x7");
    check("day mean", day.compute(gap, 1, 1), gap);
    check("session mean", session.compute(gap, 1, 1, "UTC", "24x7"), gap);
    day_bands.compute_bands(8, 3, 0, 1);
    session_bands.compute_bands(8, 3, 0, 1, "UTC", "24x7");
    check("day upper", day_bands.compute_bands(gap, 1, 1, 1).upper, gap);
    check("session lower", session_bands.compute_bands(gap, 1, 1, 1, "UTC", "24x7").lower, gap);

    // The rounded mean squared exceeds the rounded second moment.
    const double x = 0.1;
    const double mean = x * 3 / 3;
    check("day spread", ta::VWAP{}.compute_bands(x, 3, 0, 1).upper, mean);
    check("session spread", ta::VWAP{}.compute_bands(x, 3, 0, 1, "UTC", "24x7").lower,
          mean);
    check("anchored spread", ta::AnchoredVWAP{}.compute_bands(x, 3, true, 1).upper, mean);

    // No calendar: start 48 hours before the epoch and restart at each UTC midnight.
    ta::VWAP hourly;
    constexpr int64_t hour_ms = 3'600'000;
    int64_t ms = -48 * hour_ms;
    const auto utc_day = [&](const char* date, int open) {
        // One unit per hour at open, open + 2, ..., open + 2*h.
        // The mean of these h+1 prices is (open + (open + 2*h)) / 2 = open + h.
        for (int h = 0; h < 24; ++h, ms += hour_ms)
            check(date, hourly.compute(open + 2 * h, 1, ms), open + h);
    };
    utc_day("VWAP 1969-12-30", 10);  // 10 through 33
    utc_day("VWAP 1969-12-31", 20);  // 20 through 43
    utc_day("VWAP 1970-01-01", 30);  // 30 through 53
    utc_day("VWAP 1970-01-02", 40);  // 40 through 63
    check("VWAP 1971-01-01", hourly.compute(50, 2, 365 * 24 * hour_ms), 50);  // 50*2/2
    return ta_na_cases::failures != 0;
}
