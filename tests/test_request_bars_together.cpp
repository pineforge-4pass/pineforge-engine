#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/pine_host_reads.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A request takes the finer bars that only join its period all at once. Beside a short one
// with lookahead, whose bars don't go together, it takes them one by one. What it reads is
// the same, to the last digit of a sum. The prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, closes = 15 * 60;     // from Monday to Friday

struct Way {
    const char* name;
    bool ahead, gaps, rows;
};

class Host final : public source::PineStrategyHost {
public:
    Host(const char* timeframe, const Way& way, bool beside) : timeframe_(timeframe), way_(way), beside_(beside) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

    // Each bar as the request reads it, and what it holds as a bar of the chart begins
    // its calculation.
    std::vector<Bar> read;
    int emptied = 0;  // how often its value was taken away

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (way_.rows) register_security_lower_tf_eval(0, timeframe_, input_tf_);
        else register_security_eval(0, timeframe_, input_tf_, way_.ahead, way_.gaps);
        // With lookahead and shorter than a bar of the chart: this one lets no bars go together.
        if (beside_) register_security_eval(1, "30", input_tf_, true, false);
    }
    void evaluate_security(int request, const Bar& bar, bool) override {
        if (!request) read.push_back(now_ = bar);
    }
    void clear_security(int request) override {
        if (request) return;
        now_ = {};
        ++emptied;
    }
    void on_source_bar(const Bar&) override { read.push_back(now_); }

    const char* const timeframe_;
    const Way way_;
    const bool beside_;
    Bar now_{};
};

// Thirds, sevenths and ninths: a sum of them depends on its order.
std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    for (int day = 0; day < 12; ++day) {
        if (day % 7 > 4) continue;
        for (int time = opens; time < closes; time += minutes) {
            const int at = static_cast<int>(bars.size());
            const double price = 100 + at * 7919 % 1000 / 7.0;
            bars.push_back({price, price + 1 / 3.0, price - 1 / 7.0, price + 1 / 9.0, 1 + at * 10007 % 997 / 9.0,
                            monday + day * day_ms + time * minute});
        }
    }
    return bars;
}

std::uint64_t rounds() {
#if PINEFORGE_LIBRARY_DEBUG_CHECKS
    return source::detail::request_rounds_for_test;
#else
    return 0;
#endif
}

struct Read {
    std::vector<Bar> bars;
    std::uint64_t rounds = 0;
    int emptied = 0;
};

std::optional<Read> run(const char* timeframe, const Way& way, bool beside) {
    const auto chart = bars_of(60), finer = bars_of(1);
    Host host(timeframe, way, beside);
    const auto before = rounds();
    if (!host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "1")) return std::nullopt;
    host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.read.size() <= chart.size()) {
        std::cerr << "NOT COMPARED " << timeframe << way.name << ": '" << host.last_error() << "', "
                  << host.read.size() << " readings over " << chart.size() << " bars\n";
        return std::nullopt;
    }
    return Read{host.read, rounds() - before, host.emptied};
}
}  // namespace

int main() {
    constexpr Way ended{"", false, false, false}, gaps{", with gaps", false, true, false},
        ahead{", with lookahead", true, false, false}, both{", with lookahead and gaps", true, true, false},
        rows{", as rows", false, false, true};
    bool ok = true;
    const auto compare = [&](const char* timeframe, const Way& way) {
        const auto together = run(timeframe, way, false), apart = run(timeframe, way, true);
        if (!together || !apart) {
            ok = false;
            return;
        }
        const auto &one = together->bars, &other = apart->bars;
        std::size_t at = 0;
        while (at < one.size() && at < other.size() && !std::memcmp(&one[at], &other[at], sizeof(Bar))) ++at;
        const bool same = at == one.size() && at == other.size() && together->emptied == apart->emptied;
        // The release library doesn't count.
        const bool two_ways = rounds() == 0 || together->rounds < apart->rounds;
        (same && two_ways ? std::cout : std::cerr)
            << (same && two_ways ? "" : "FAIL ") << timeframe << way.name << ": " << at << " readings the same of "
            << one.size() << " and " << other.size() << ", emptied " << together->emptied << " and " << apart->emptied
            << " times, in " << together->rounds << " rounds alone and in " << apart->rounds
            << " beside the other request\n";
        ok = ok && same && two_ways;
    };
    for (const char* timeframe : {"30", "60", "120", "240", "D", "W"})
        for (const auto& way : {ended, gaps}) compare(timeframe, way);
    for (const char* timeframe : {"120", "240", "D", "W"})
        for (const auto& way : {ahead, both}) compare(timeframe, way);
    for (const char* timeframe : {"1", "5"}) compare(timeframe, rows);
    return ok ? 0 : 1;
}
