#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr int quarters_per_day = 96;
constexpr std::int64_t quarter_ms = 15 * 60 * 1000;
constexpr std::int64_t day_ms = quarters_per_day * quarter_ms;
constexpr std::int64_t monday = 11 * day_ms;  // Monday after the second Sunday of 1970.

struct Feed {
    std::array<Bar, 14> daily{};
    std::vector<Bar> quarters;

    Feed() {
        for (std::size_t d = 0; d < daily.size(); ++d) {
            for (int q = 0; q < quarters_per_day; ++q) {
                const double price = 300 + 100 * static_cast<int>(3 * d % 17) + (17 * q % 97);
                const auto stamp = monday + static_cast<std::int64_t>(d) * day_ms + q * quarter_ms;
                quarters.push_back({price, price, price, price, 1, stamp});
                auto& day = daily[d];
                if (q == 0) {
                    day = quarters.back();
                } else {
                    day.high = std::max(day.high, price);
                    day.low = std::min(day.low, price);
                    day.close = price;
                    day.volume += 1;
                }
            }
        }
    }
};

struct Reading {
    std::int64_t day_open;
    double week_close;
    Bar half_hour;
};

struct DailyRequests final : source::PineStrategyHost {
    double week_close = na<double>();
    Bar half_hour{};
    std::vector<Reading> reads;

    DailyRequests() {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, true, false, false);
        register_security_eval(1, "30", input_tf_, false, false, false);
    }

    void evaluate_security(int id, const Bar& bar, bool) override {
        if (id == 0) week_close = bar.close;
        if (id == 1) half_hour = bar;
    }

    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, week_close, half_hour});
    }
};

int not_compared(const std::string& reason) {
    for (const char* row : {"R1", "R2", "R3"})
        std::fprintf(stderr, "%s NOT COMPARED: %s\n", row, reason.c_str());
    return 1;
}

int check_close(const char* row, std::size_t day, double actual, double expected) {
    const bool ok = actual == expected;
    std::printf("%s day=%zu %s close expected=%g actual=%g\n",
                row, day, ok ? "PASS" : "FAIL", expected, actual);
    return ok ? 0 : 1;
}

} // namespace

int main() {
    const Feed feed;
    DailyRequests requests;
    if (!requests.set_aux_security_feed(feed.quarters.data(),
                                        static_cast<int>(feed.quarters.size()), "15"))
        return not_compared("quarter-hour input expected=accepted actual=refused: "
                            + requests.last_error());
    requests.run(feed.daily.data(), static_cast<int>(feed.daily.size()), "1D", "1D");
    if (!requests.last_error().empty())
        return not_compared("daily run expected=success actual=" + requests.last_error());
    if (requests.reads.size() != feed.daily.size())
        return not_compared("daily count expected=" + std::to_string(feed.daily.size())
                            + " actual=" + std::to_string(requests.reads.size()));
    for (std::size_t d = 0; d < feed.daily.size(); ++d) {
        if (requests.reads[d].day_open != feed.daily[d].timestamp)
            return not_compared("daily timestamp expected=" + std::to_string(feed.daily[d].timestamp)
                                + " actual=" + std::to_string(requests.reads[d].day_open));
    }

    int failures = 0;
    for (std::size_t d = 0; d < feed.daily.size(); ++d) {
        const auto& read = requests.reads[d];
        if (d % 7 != 6) {
            // R1: own symbol, weekly close on historical daily bars, lookahead on, gaps off,
            // no offset. Each Monday through Saturday reads the following Sunday's close.
            // measured on TradingView with owned scripts (2026-12-03)
            failures += check_close("R1", d, read.week_close, feed.daily[d - d % 7 + 6].close);
        } else {
            // R2: own symbol, weekly close on historical daily bars, lookahead on, gaps off,
            // no offset. Each Sunday reads its own week's final close.
            // measured on TradingView with owned scripts (2026-12-03)
            failures += check_close("R2", d, read.week_close, feed.daily[d].close);
        }
        // R3: own symbol, half-hour close on historical daily bars, lookahead off, gaps off,
        // no offset. The last half-hour opens on the penultimate quarter and ends at the daily close.
        // measured on TradingView with owned scripts (2026-12-03)
        const auto expected_open = feed.quarters[(d + 1) * quarters_per_day - 2].timestamp;
        const bool ok = read.half_hour.timestamp == expected_open
            && read.half_hour.close == feed.daily[d].close;
        std::printf("R3 day=%zu %s open expected=%lld actual=%lld close expected=%g actual=%g\n",
                    d, ok ? "PASS" : "FAIL", static_cast<long long>(expected_open),
                    static_cast<long long>(read.half_hour.timestamp),
                    feed.daily[d].close, read.half_hour.close);
        if (!ok) ++failures;
    }
    return failures == 0 ? 0 : 1;
}
