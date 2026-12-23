#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t quarter = 15 * 60'000;
constexpr std::int64_t day = 96 * quarter;

struct Reading {
    std::int64_t stamp;
    double weekly;
    double completed;
    Bar half_hour;
};

struct DailyChart final : source::PineStrategyHost {
    bool lookahead;
    double weekly = na<double>();
    double completed = na<double>();
    Bar half_hour{};
    std::vector<Reading> reads;

    explicit DailyChart(bool ahead) : lookahead(ahead) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, lookahead, false, false);
        register_security_eval(1, "30", input_tf_, false, false, false);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 0) {
            weekly = bar.close;
            if (complete) completed = bar.close;
        } else if (id == 1) {
            half_hour = bar;
        }
    }

    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, weekly, completed, half_hour});
    }
};

bool read_days(const char* name, DailyChart& host, const std::vector<Bar>& days,
               const std::vector<Bar>& quarters) {
    if (!host.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15")) {
        std::fprintf(stderr, "%s NOT COMPARED: expected quarter feed accepted, got refused: %s\n",
                     name, host.last_error().c_str());
        return false;
    }
    host.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    if (!host.last_error().empty() || host.reads.size() != days.size()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected %zu reads and no error, got %zu, error '%s'\n",
                     name, days.size(), host.reads.size(), host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < days.size(); ++i) {
        if (host.reads[i].stamp != days[i].timestamp) {
            std::fprintf(stderr, "%s NOT COMPARED: day %zu expected open %lld, got %lld\n",
                         name, i, static_cast<long long>(days[i].timestamp),
                         static_cast<long long>(host.reads[i].stamp));
            return false;
        }
    }
    return true;
}

bool check_close(const char* name, std::size_t index, const char* field,
                 double actual, double expected) {
    if (actual == expected || (is_na(expected) && is_na(actual))) return true;
    std::fprintf(stderr, "%s FAIL: day %zu %s expected %g, got %g\n",
                 name, index, field, expected, actual);
    return false;
}

bool continuous_days() {
    const char* name = "continuous days";
    std::vector<Bar> days, quarters;
    for (int d = 0; d < 14; ++d) {
        const auto stamp = (11 + d) * day;
        const double base = 300 + 100 * (3 * d % 17);
        for (int q = 0; q < 96; ++q) {
            const double price = base + (17 * q % 97);
            quarters.push_back({price, price, price, price, 1, stamp + q * quarter});
            if (q == 0) {
                days.push_back(quarters.back());
            } else {
                Bar& bar = days.back();
                bar.low = std::min(bar.low, price);
                bar.high = std::max(bar.high, price);
                bar.close = price;
                ++bar.volume;
            }
        }
    }

    DailyChart host(true);
    if (!read_days(name, host, days, quarters)) return false;
    for (std::size_t d = 0; d < days.size(); ++d) {
        // Rule 24 takes the last of 48 half hours. Quarter 95 adds 63 to the open.
        const auto open = days[d].timestamp + 47 * 2 * quarter;
        const auto& half = host.reads[d].half_hour;
        if (half.timestamp != open) {
            std::fprintf(stderr, "%s FAIL: day %zu half hour open expected %lld, got %lld\n",
                         name, d, static_cast<long long>(open), static_cast<long long>(half.timestamp));
            return false;
        }
        if (!check_close(name, d, "half hour close", half.close, days[d].open + 63)) return false;
    }
    return check_close(name, 6, "week close", host.reads[6].weekly, 463)
        && check_close(name, 13, "week close", host.reads[13].weekly, 863);
}

bool shortened_week(const char* name, const char* type, bool lookahead) {
    constexpr std::int64_t first_evening = 1'743'973'200'000;
    std::vector<Bar> days, quarters;
    for (int date : {6, 7, 8, 9, 10, 13, 14, 15, 16, 20, 21}) {
        const auto stamp = first_evening + (date - 6) * day;
        const double price = 100 + date;
        days.push_back({price, price, price, price, 2, stamp});
        for (int q : {4, 95}) {
            quarters.push_back({price, price, price, price, 1, stamp + q * quarter});
        }
    }

    DailyChart host(lookahead);
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("1700-1700");
    host.set_syminfo_type(type);
    if (!read_days(name, host, days, quarters)) return false;

    // Sample either side of the missing day. With lookahead each day reads the
    // last price of its own week. Without it the prior price stays while the
    // next week is still forming.
    const auto& reads = host.reads;
    // expectation corrected: with lookahead na, 110 and no row -> 110, 116 and 121, because over
    // history such a request reads its whole week from the first day on.
    return check_close(name, 3, "completed week", reads[3].completed, lookahead ? 110 : na<double>())
        && check_close(name, 4, "completed week", reads[4].completed, 110)
        && check_close(name, 7, "completed week", reads[7].completed, lookahead ? 116 : 110)
        && check_close(name, 9, "completed week", reads[9].completed, 116)
        && check_close(name, 9, "visible week", reads[9].weekly, lookahead ? 121 : 116);
}

}  // namespace

int main() {
    return continuous_days()
        && shortened_week("short week without lookahead", "cfd", false)
        && shortened_week("short futures week without lookahead", "futures", false)
        && shortened_week("short week with lookahead", "cfd", true) ? 0 : 1;
}
