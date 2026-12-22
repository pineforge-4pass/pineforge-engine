// Synthetic inputs only. Report each control before checking its boundary.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <system_error>
#include <vector>

namespace {
using namespace pineforge;

class CloseReader final : public source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        register_security_eval(0, "OTHER", "1", "1", false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        current.push_back(bar.close);
        previous.push_back(prev_chart_close());
    }
    void on_source_bar(const Bar&) override {
        chart_previous.push_back(prev_chart_close());
    }
    std::vector<double> current, previous, chart_previous;
};

// History offsets belong to the requested feed. The previous close is close[1].
bool foreign_previous_close() {
    constexpr std::int64_t minute = 60000;
    const Bar chart[] = {{1,1,1,1,1,minute}, {2,2,2,2,1,2*minute}, {3,3,3,3,1,3*minute}};
    // Delivery precedes chart publication. Leave a gap so the second
    // callback sees chart history 1, distinct from the feed's 8.
    const Bar feed[] = {{8,8,8,8,1,minute}, {9,9,9,9,1,3*minute}};
    const std::int64_t closes[] = {2*minute, 4*minute};
    CloseReader reader;
    if (!reader.set_symbol_feed("OTHER", "1", feed, closes, 2)) {
        std::fprintf(stderr, "NOT COMPARED foreign_previous_close: expected feed accepted, got %s\n",
                     reader.last_error().c_str());
        return false;
    }
    reader.run(chart, 3, "1", "1");
    if (!reader.last_error().empty() || reader.previous.size() != 2 ||
        reader.chart_previous.size() != 3) {
        std::fprintf(stderr, "NOT COMPARED foreign_previous_close: expected 2 feed, 3 chart, no error;"
                     " got %zu feed, %zu chart, error '%s'\n", reader.previous.size(),
                     reader.chart_previous.size(), reader.last_error().c_str());
        return false;
    }
    if (reader.current[0] != feed[0].close || reader.current[1] != feed[1].close ||
        !std::isnan(reader.previous[0]) || reader.chart_previous[1] != chart[0].close) {
        std::fprintf(stderr, "NOT COMPARED foreign_previous_close: expected closes %g,%g,"
                     " first previous NaN, chart previous %g; got %g,%g,%g,%g\n",
                     feed[0].close, feed[1].close, chart[0].close, reader.current[0],
                     reader.current[1], reader.previous[0], reader.chart_previous[1]);
        return false;
    }
    std::puts("PASS foreign_previous_close control: delivered bars, first and chart history");
    if (reader.previous[1] != feed[0].close) {
        std::fprintf(stderr, "FAIL foreign_previous_close: got %g, expected %g\n",
                     reader.previous[1], feed[0].close);
        return false;
    }
    return true;
}

// The last representable UTC minute starts at 07:12. The session closes
// there even though neither a full two-minute cell nor the next day fits.
bool upper_edge_bucket_end() {
    constexpr std::int64_t minute = 60000;
    constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    constexpr auto close = limit - limit % minute;
    static_assert(close % (1440 * minute) == (7 * 60 + 12) * minute);
    const auto end = [](std::int64_t at, std::int64_t seconds) {
        return session_intraday_bucket_end_ms(at, seconds, "UTC", "0711-0712");
    };
    // On the preceding day even the next session open fits.
    constexpr auto prior_close = close - 1440 * minute;
    const auto control = end(prior_close - minute, 60);
    if (control != prior_close) {
        std::fprintf(stderr, "NOT COMPARED upper_edge_bucket_end: one-minute end %lld, expected %lld\n",
                     static_cast<long long>(control), static_cast<long long>(prior_close));
        return false;
    }
    std::puts("PASS upper_edge_bucket_end control: one-minute bucket");
    try {
        const auto got = end(close - minute, 120);
        if (got != close) {
            std::fprintf(stderr, "FAIL upper_edge_bucket_end: got %lld, expected %lld\n",
                         static_cast<long long>(got), static_cast<long long>(close));
            return false;
        }
    } catch (const std::system_error& error) {
        std::fprintf(stderr, "FAIL upper_edge_bucket_end: got %s, expected %lld\n",
                     error.what(), static_cast<long long>(close));
        return false;
    }
    return true;
}
} // namespace

int main() {
    int failures = 0;
    if (!foreign_previous_close()) ++failures;
    if (!upper_edge_bucket_end()) ++failures;
    return failures == 0 ? 0 : 1;
}
