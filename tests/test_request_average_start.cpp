#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_ta_length.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr std::size_t count = 5;
constexpr const char* symbols[] = {"TEST:FIXED", "TEST:UP", "TEST:DOWN"};

struct Sample {
    std::int64_t open;
    double ema, rma, middle, tsi;
};

struct Indicators {
    source::PineEma ema{3};
    source::PineFixedRma rma{3};
    source::PineKc kc{3, 2};
    source::PineTsi tsi{2, 3};

    Sample read(const Bar& bar) {
        const double c = bar.close;
        return {bar.timestamp, ema.compute(c), rma.compute(c),
                kc.compute(c, bar.high, bar.low, c).middle, tsi.compute(c)};
    }
};

class Host final : public source::PineStrategyHost {
    Indicators chart;
    std::array<Indicators, 3> requests;
    std::map<std::string, Sample> latest;

public:
    std::array<std::size_t, 3> delivered{};
    std::vector<std::array<Sample, 3>> rows;

    void configure_security_evaluators() override {
        for (int id = 0; id < 3; ++id)
            register_security_eval(id, symbols[id], "1", input_tf_, false, false, false);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        ++delivered.at(id);
        latest[symbols[id]] = requests.at(id).read(bar);
    }

    void on_source_bar(const Bar& bar) override {
        // The symbol changes with the chart price. Each feed keeps its own history.
        const std::string symbol = bar.close > 15 ? "TEST:DOWN" : "TEST:UP";
        rows.push_back({chart.read(bar), latest["TEST:FIXED"], latest[symbol]});
    }
};

using Bars = std::array<Bar, count>;

Bars bars(double offset, double direction) {
    constexpr double prices[] = {6, 18, 12, 30, 24};
    Bars result{};
    for (std::size_t i = 0; i < count; ++i) {
        const double c = offset + direction * prices[i];
        result[i] = {c, c, c, c, 1, (static_cast<std::int64_t>(i) + 1) * minute};
    }
    return result;
}

int failures = 0;

void expect(const char* context, std::size_t i, const char* name, double actual, double wanted) {
    if (actual == wanted || (is_na(actual) && is_na(wanted))) return;
    std::fprintf(stderr, "FAIL %s bar %zu %s: expected %.17g, got %.17g\n",
                 context, i, name, wanted, actual);
    ++failures;
}

void check(const char* context, std::size_t i, const Sample& got, double offset, double sign) {
    const double missing = na<double>();
    // Wait for three prices. EMA and the middle line then take half the gap;
    // RMA takes a third. Shifting or reflecting prices also shifts or reflects the means.
    const double seed = (6.0 + 18 + 12) / 3;  // 12
    const double ema[] = {missing, missing, seed, (12.0 + 30) / 2, (21.0 + 24) / 2};
    const double rma[] = {missing, missing, seed, (2 * 12.0 + 30) / 3, (2 * 18.0 + 24) / 3};
    // Changes +12, -6, +18 seed signed and absolute means of 24/3 and 36/3.
    // The next change -6 gives (8-6)/2 = 1 and (12+6)/2 = 9. Two means are
    // ready only at index 4. Reflection reverses just the numerator.
    const double first = ((8.0 + 1) / 2) / ((12.0 + 9) / 2);
    expect(context, i, "ema", got.ema, offset + sign * ema[i]);
    expect(context, i, "rma", got.rma, offset + sign * rma[i]);
    expect(context, i, "kc middle", got.middle, offset + sign * ema[i]);
    expect(context, i, "tsi", got.tsi, i == 4 ? sign * first : missing);
}
}  // namespace

int main() {
    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    const Bars chart = bars(0, 1);
    const Bars feeds[] = {bars(30, 1), bars(60, 1), bars(120, -1)};
    std::int64_t ends[count];
    for (std::size_t i = 0; i < count; ++i) ends[i] = chart[i].timestamp + minute;
    for (int id = 0; id < 3; ++id) {
        if (!host.set_symbol_feed(symbols[id], "1", feeds[id].data(), ends, count)) {
            std::fprintf(stderr, "NOT COMPARED: expected %s feed accepted, got rejection: %s\n",
                         symbols[id], host.last_error().c_str());
            return 1;
        }
    }
    host.run(chart.data(), count, "1", "1");
    if (!host.last_error().empty() || host.rows.size() != count) {
        std::fprintf(stderr, "NOT COMPARED: expected %zu bars and no error, got %zu and '%s'\n",
                     count, host.rows.size(), host.last_error().c_str());
        return 1;
    }
    for (int id = 0; id < 3; ++id) {
        if (host.delivered[id] == count) continue;
        std::fprintf(stderr, "NOT COMPARED: %s expected %zu bars, got %zu\n",
                     symbols[id], count, host.delivered[id]);
        return 1;
    }
    const char* contexts[] = {"chart", "fixed symbol", "series symbol"};
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t j = 0; j < host.rows[i].size(); ++j) {
            const auto open = host.rows[i][j].open;
            if (open == chart[i].timestamp) continue;
            std::fprintf(stderr, "NOT COMPARED: %s bar %zu expected open %lld, got %lld\n",
                         contexts[j], i, static_cast<long long>(chart[i].timestamp),
                         static_cast<long long>(open));
            return 1;
        }
    }
    // Only 18, 30 and 24 exceed 15, selecting the reflected feed.
    constexpr bool down[] = {false, true, false, true, true};
    for (std::size_t i = 0; i < count; ++i) {
        const auto& row = host.rows[i];
        check(contexts[0], i, row[0], 0, 1);
        check(contexts[1], i, row[1], 30, 1);
        check(contexts[2], i, row[2], down[i] ? 120 : 60, down[i] ? -1 : 1);
    }
    return failures == 0 ? 0 : 1;
}
