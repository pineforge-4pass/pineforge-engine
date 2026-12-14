#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

using namespace pineforge;

namespace {
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = 4 * 86'400'000LL;

struct Requests final : source::PineStrategyHost {
    struct Reading {
        Bar published{}, selected{}, last{};
        std::size_t count = 0;
        std::vector<std::int64_t> direct;
    } current;
    std::vector<Reading> chart;

    void evaluate_security(int id, const Bar& bar, bool publish) override {
        if (id == 0) {
            if (publish) current.published = bar;
            if (current_request_delivery(id).eligible) current.selected = bar;
        } else if (publish) {
            current.last = bar;
            if (id == 1) current.count = security_lower_tf_sub_bar_index(id) + 1;
            else current.direct.push_back((bar.timestamp - start) / minute);
        }
    }

    void on_source_bar(const Bar&) override {
        chart.push_back(current);
        current.direct.clear();
    }

    Requests() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    void tuple() { register_security_eval(0, "10", "5", true, false); }
    void array() { register_security_lower_tf_eval(1, "5", "5"); }
    void direct() { register_security_eval(2, "5", "5", false, false); }

    bool collect(bool magnify, int end, int omit = -1) {
        std::vector<Bar> bars;
        for (int m = 0; m < end; m += 5) {
            if (m == omit) continue;
            const double p = 100 + m;
            bars.push_back({p, p + 1, p - 1, p, 1, start + m * minute});
        }
        run(bars.data(), static_cast<int>(bars.size()), "5", "30", magnify);
        if (last_error().empty() && chart.size() == 2) return true;
        std::cerr << "NOT COMPARED: expected two chart closes without errors, got "
                  << chart.size() << " " << last_error() << " magnifier=" << magnify << '\n';
        return false;
    }
};

bool clipped_endpoint(bool magnify) {
    Requests run;
    run.set_syminfo_session("0000-0045:1234567");
    run.tuple();
    if (!run.collect(magnify, 45)) return false;
    const auto& tail = run.chart.back().published;
    if (tail.timestamp == start + 40 * minute && tail.close == 140) return true;
    std::cerr << "FAIL clipped endpoint: expected 00:40/140, got "
              << (tail.timestamp - start) / minute << "/" << tail.close
              << " magnifier=" << magnify << '\n';
    return false;
}

bool independent_array(bool magnify) {
    for (bool gated : {false, true}) {
        Requests run;
        run.array();
        if (gated) run.tuple();
        if (!run.collect(magnify, 60)) return false;
        const auto& first = run.chart.front();
        if (first.count != 6 || first.last.timestamp != start + 25 * minute
            || first.last.close != 125) {
            std::cerr << "FAIL first array: expected 6/00:25/125, got " << first.count
                      << "/" << (first.last.timestamp - start) / minute << "/" << first.last.close
                      << " gated=" << gated << " magnifier=" << magnify << '\n';
            return false;
        }
    }
    return true;
}

bool successor_wait(bool magnify) {
    Requests run;
    run.tuple();
    run.direct();
    if (!run.collect(magnify, 60, 25)) return false;
    const auto& before = run.chart.front();
    const auto& after = run.chart.back();
    if (before.direct == std::vector<std::int64_t>{0, 5, 10, 15, 20}
        && after.direct == std::vector<std::int64_t>{30, 35, 40, 45, 50, 55}
        && before.selected.timestamp == start) return true;
    std::cerr << "FAIL successor wait: expected 0..20 then 30..55 by 5, first selection 0; got";
    for (const auto& row : run.chart) {
        for (auto m : row.direct) std::cerr << ' ' << m;
        std::cerr << " (selected " << (row.selected.timestamp - start) / minute << ")";
    }
    std::cerr << " magnifier=" << magnify << '\n';
    return false;
}
} // namespace

int main() {
    int failed = 0;
    for (bool magnify : {false, true}) {
        failed += !clipped_endpoint(magnify);
        failed += !independent_array(magnify);
        failed += !successor_wait(magnify);
    }
    return failed != 0;
}

// waits for the repeated-slot recording (S29)
// Successor selection in successor_wait(), for both magnifier settings:
//     && after.selected.timestamp == start + 30 * minute
