#include <pineforge/source/magnifier_intrabars.hpp>

int main() {
    using namespace pineforge;
    constexpr int minute = 60000;
    const Bar feed[] = {
        {60, 62, 59, 61, 2, 0},
        {61, 64, 58, 63, 3, minute},
        {70, 74, 69, 73, 4, 20 * minute},
        {71, 99, 40, 72, 5, 31 * minute},
    };
    // A closed minute cannot split a pair or contribute any of its prices.
    for (int n : {3, 4}) {
        const auto path = source::tradingview_magnifier_bars(
            feed, n, "1", "15", "0000-0030", "UTC");
        if (path.size() != 2) return 1;
        const auto& pair = path.front();
        if (pair.timestamp != 0 || pair.open != 60 || pair.high != 64 || pair.low != 58
            || pair.close != 63 || pair.volume != 5) return 2;
        if (path.back().timestamp != 20 * minute || path.back().open != 70) return 3;
    }
    // An unknown session still leaves the supplied bars intact.
    const auto raw = source::tradingview_magnifier_bars(feed, 4, "1", "15", "bad", "UTC");
    return raw.size() == 4 && raw.back().timestamp == 31 * minute ? 0 : 4;
}
