#pragma once

// Which requested bar of 75 minutes each chart bar shows, and where it shows
// none yet, is as on TradingView. No engine output supplies any of it.
// The 40 closes are made up: 3001 + (17 * row) % 40 * 23, with cents that
// begin at 07 and grow by 13 a row. So all differ, none is a price of another
// feed in these tests, and a row read too early or too late orders another size.
// A: chart30/request75, gaps_on/off, lookahead_off, 96 chart bars.
// B: chart60/request75, lookahead_on/off, gaps_off, 48 chart bars.
// Minutes are counted from 2024-01-01 00:00 UTC.
// This header contains only inputs and expectations, nothing of a run.
#include <cstdint>

namespace tv_fixed_period_75_fact {
constexpr std::int64_t kOriginMs = 1704067200000LL;
constexpr std::int64_t kMinuteMs = 60000;
struct RequestedBar { int open_minute; int close_minute; double value; };
inline constexpr RequestedBar kBars[] = {
    {0, 75, 3001.07},
    {75, 150, 3392.20},
    {150, 225, 3783.33},
    {225, 300, 3254.46},
    {300, 375, 3645.59},
    {375, 450, 3116.72},
    {450, 525, 3507.85},
    {525, 600, 3898.98},
    {600, 675, 3369.11},
    {675, 750, 3760.24},
    {750, 825, 3231.37},
    {825, 900, 3622.50},
    {900, 975, 3093.63},
    {975, 1050, 3484.76},
    {1050, 1125, 3875.89},
    {1125, 1200, 3346.02},
    {1200, 1275, 3737.15},
    {1275, 1350, 3208.28},
    {1350, 1425, 3599.41},
    {1425, 1440, 3070.54},
    {1440, 1515, 3461.67},
    {1515, 1590, 3852.80},
    {1590, 1665, 3323.93},
    {1665, 1740, 3714.06},
    {1740, 1815, 3185.19},
    {1815, 1890, 3576.32},
    {1890, 1965, 3047.45},
    {1965, 2040, 3438.58},
    {2040, 2115, 3829.71},
    {2115, 2190, 3300.84},
    {2190, 2265, 3691.97},
    {2265, 2340, 3162.10},
    {2340, 2415, 3553.23},
    {2415, 2490, 3024.36},
    {2490, 2565, 3415.49},
    {2565, 2640, 3806.62},
    {2640, 2715, 3277.75},
    {2715, 2790, 3668.88},
    {2790, 2865, 3139.01},
    {2865, 2880, 3530.14},
};
constexpr int kBarCount = 40;
constexpr int kChart30Bars = 96;
inline constexpr int kChart30GapsOn[kChart30Bars] = {
    -1,-1,0,-1,1,-1,-1,2,-1,3,-1,-1,4,-1,5,-1,
    -1,6,-1,7,-1,-1,8,-1,9,-1,-1,10,-1,11,-1,-1,
    12,-1,13,-1,-1,14,-1,15,-1,-1,16,-1,17,-1,-1,19,
    -1,-1,20,-1,21,-1,-1,22,-1,23,-1,-1,24,-1,25,-1,
    -1,26,-1,27,-1,-1,28,-1,29,-1,-1,30,-1,31,-1,-1,
    32,-1,33,-1,-1,34,-1,35,-1,-1,36,-1,37,-1,-1,39,
};
inline constexpr int kChart30GapsOff[kChart30Bars] = {
    -1,-1,0,0,1,1,1,2,2,3,3,3,4,4,5,5,
    5,6,6,7,7,7,8,8,9,9,9,10,10,11,11,11,
    12,12,13,13,13,14,14,15,15,15,16,16,17,17,17,19,
    19,19,20,20,21,21,21,22,22,23,23,23,24,24,25,25,
    25,26,26,27,27,27,28,28,29,29,29,30,30,31,31,31,
    32,32,33,33,33,34,34,35,35,35,36,36,37,37,37,39,
};
constexpr int kChart60Bars = 48;
inline constexpr int kChart60LookaheadOn[kChart60Bars] = {
    0,0,1,2,3,4,4,5,6,7,8,8,9,10,11,12,
    12,13,14,15,16,16,17,18,20,20,21,22,23,24,24,25,
    26,27,28,28,29,30,31,32,32,33,34,35,36,36,37,38,
};
inline constexpr int kChart60LookaheadOff[kChart60Bars] = {
    -1,0,1,2,3,3,4,5,6,7,7,8,9,10,11,11,
    12,13,14,15,15,16,17,19,19,20,21,22,23,23,24,25,
    26,27,27,28,29,30,31,31,32,33,34,35,35,36,37,39,
};
} // namespace tv_fixed_period_75_fact
