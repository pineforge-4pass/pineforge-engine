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
        Bar published{}, last{};
        std::size_t count = 0;
        std::vector<std::int64_t> direct;
    } current;
    std::vector<Reading> chart;

    void evaluate_security(int id, const Bar& bar, bool publish) override {
        if (id == 0) {
            if (publish) current.published = bar;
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

// With lookahead the script reads the first finer bar of its chart bar. The
// recorded daily chart in test_ltf_lookahead_first_bucket.cpp shows it, and
// TradingView doesn't know how the bars came in.
// expectation corrected: 00:40/140 -> 00:30/135 here and 00:50/155 -> 00:30/135
// below, because one feed of finer bars gave the chart bar's last one.
bool clipped_endpoint(bool magnify) {
    Requests run;
    run.set_syminfo_session("0000-0045:1234567");
    run.tuple();
    if (!run.collect(magnify, 45)) return false;
    const auto& tail = run.chart.back().published;
    if (tail.timestamp == start + 30 * minute && tail.close == 135) return true;
    std::cerr << "FAIL clipped endpoint: expected 00:30/135, got "
              << (tail.timestamp - start) / minute << "/" << tail.close
              << " magnifier=" << magnify << '\n';
    return false;
}

bool full_endpoint(bool magnify) {
    Requests run;
    run.tuple();
    if (!run.collect(magnify, 60)) return false;
    const auto& tail = run.chart.back().published;
    if (tail.timestamp == start + 30 * minute && tail.close == 135) return true;
    std::cerr << "FAIL full endpoint: expected 00:30/135, got "
              << (tail.timestamp - start) / minute << "/" << tail.close
              << " magnifier=" << magnify << '\n';
    return false;
}

bool fixed_request_at_history_halts() {
    struct Host final : source::PineStrategyHost {
        std::vector<double> reads;
        double latest = 0;
        void configure_security_evaluators() override {
            register_security_eval(0, "75", input_tf_, false, false);
        }
        void evaluate_security(int, const Bar& bar, bool complete) override {
            if (complete) latest = bar.close;
        }
        void snapshot_script_state() override {}
        void restore_script_state() override {}
        void commit_script_state() override {}
        void on_source_bar(const Bar&) override { reads.push_back(latest); }
    } host;
    source::PineStrategyConfig config{};
    config.calc_on_every_history_tick = true;
    config.varip_storage = source::PineVaripStorage::OutsideStore;
    host.configure_pine_strategy(config);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_mintick(1);
    // The finer feed stops before the requested close. The second
    // chart bar supplies the horizon that makes the exchange bar visible.
    const Bar bars[] = {{100, 105, 97, 101, 10, start},
                        {101, 106, 98, 104, 10, start + 60 * minute}};
    const Bar official{100, 107, 97, 103, 20, start};
    if (!host.set_native_security_feed("75", &official, 1)
        || !host.set_aux_security_feed(bars, 2, "5")) {
        std::cerr << "NOT COMPARED: expected both feeds installed, got " << host.last_error() << '\n';
        return false;
    }
    host.run(bars, 2, "60", "60");
    if (!host.last_error().empty() || host.reads.size() != 8) {
        std::cerr << "NOT COMPARED: expected eight history calculations, got "
                  << host.reads.size() << " " << host.last_error() << '\n';
        return false;
    }
    // HEAD's outcome kept; no TradingView reading (probe row :4)
    if (host.reads == std::vector<double>{0, 0, 0, 0, 0, 0, 0, 103}) return true;
    std::cerr << "FAIL fixed request: expected the exchange close only at the second bar's close, got";
    for (double value : host.reads) std::cerr << ' ' << value;
    std::cerr << '\n';
    return false;
}

bool prior_candle_at_break() {
    struct Host final : source::PineStrategyHost {
        Bar latest{};
        std::vector<Bar> reads;
        void configure_security_evaluators() override {
            register_security_eval(0, "5", input_tf_, true, false, true);
        }
        void evaluate_security(int, const Bar& bar, bool) override { latest = bar; }
        void on_source_bar(const Bar&) override { reads.push_back(latest); }
    } host;
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session("1700-1700");
    constexpr std::int64_t stamp = 1704751200000; // Monday at 17:00, an hour before the first trade.
    constexpr auto day = 1440 * minute;
    constexpr auto open = stamp + 60 * minute;
    const Bar chart[] = {{100, 112, 96, 108, 10, stamp},
                         {120, 129, 111, 120, 10, stamp + day},
                         {130, 140, 120, 135, 10, stamp + 2 * day}};
    const Bar children[] = {{100, 112, 96, 108, 10, open},
                            {120, 129, 111, 120, 10, open + day},
                            {130, 140, 120, 135, 10, open + 2 * day}};
    if (!host.set_aux_security_feed(children, 3, "1")) {
        std::cerr << "NOT COMPARED: expected a finer feed, got " << host.last_error() << '\n';
        return false;
    }
    host.run(chart, 3, "1D", "1D");
    const auto& seen = host.reads;
    if (!host.last_error().empty() || seen.size() != 3) {
        std::cerr << "NOT COMPARED: expected three daily reads, got "
                  << seen.size() << " " << host.last_error() << '\n';
        return false;
    }
    if (seen[0].timestamp == 0 && seen[1].timestamp == open && seen[1].close == 104
        && seen[2].timestamp == open + day && seen[2].open == 104 && seen[2].close == 120)
        return true;
    std::cerr << "FAIL prior candle: expected no first read, then closes 104 and 120; got "
              << seen[0].timestamp << ' ' << seen[1].close << ' ' << seen[2].close << '\n';
    return false;
}

bool independent_array(bool magnify) {
    for (bool both : {false, true}) {
        Requests run;
        run.array();
        if (both) run.tuple();
        if (!run.collect(magnify, 60)) return false;
        const auto& first = run.chart.front();
        if (first.count != 6 || first.last.timestamp != start + 25 * minute
            || first.last.close != 125) {
            std::cerr << "FAIL first array: expected 6/00:25/125, got " << first.count
                      << "/" << (first.last.timestamp - start) / minute << "/" << first.last.close
                      << " both=" << both << " magnifier=" << magnify << '\n';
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
        && before.published.timestamp == start
        && after.published.timestamp == start + 30 * minute) return true;
    std::cerr << "FAIL successor wait: expected 0..20 (reads 0) then 30..55 by 5 (reads 30); got";
    for (const auto& row : run.chart) {
        for (auto m : row.direct) std::cerr << ' ' << m;
        std::cerr << " (reads " << (row.published.timestamp - start) / minute << ")";
    }
    std::cerr << " magnifier=" << magnify << '\n';
    return false;
}

// The session ends at minute 45, before the second half hour ends.
// The first input of the next day must wait for that chart callback.
bool pending_close(bool magnify) {
    Requests run;
    run.set_syminfo_session("0000-0045:1234567");
    run.tuple();
    run.direct();
    std::vector<Bar> bars;
    for (int m : {0, 5, 10, 15, 20, 25, 30, 35, 40, 1440, 1445, 1450, 1455, 1460, 1465})
        bars.push_back({100, 101, 99, 100, 1, start + m * minute});
    run.run(bars.data(), static_cast<int>(bars.size()), "5", "30", magnify);
    if (!run.last_error().empty() || run.chart.size() != 3) {
        std::cerr << "NOT COMPARED: expected three chart closes without errors, got "
                  << run.chart.size() << " " << run.last_error() << " magnifier=" << magnify << '\n';
        return false;
    }
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    if (run.chart[1].direct == std::vector<std::int64_t>{30, 35, 40}
        && run.chart[2].direct == std::vector<std::int64_t>{1440, 1445, 1450, 1455, 1460, 1465})
        return true;
    std::cerr << "FAIL pending close: expected 30..40 then 1440..1465 by 5, got";
    for (auto i : {1, 2}) {
        std::cerr << " |";
        for (auto m : run.chart[i].direct) std::cerr << ' ' << m;
    }
    std::cerr << " magnifier=" << magnify << '\n';
    return false;
}
} // namespace

int main() {
    int failed = 0;
    failed += !fixed_request_at_history_halts();
    failed += !prior_candle_at_break();
    for (bool magnify : {false, true}) {
        failed += !clipped_endpoint(magnify);
        failed += !full_endpoint(magnify);
        failed += !independent_array(magnify);
        failed += !successor_wait(magnify);
        failed += !pending_close(magnify);
    }
    return failed != 0;
}
