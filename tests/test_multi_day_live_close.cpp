#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

struct TwoDay final : source::PineStrategyHost {
    struct Read { std::int64_t stamp; double close; };
    std::vector<Read> reads;
    double confirmed = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) confirmed = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, confirmed});
    }
};
}  // namespace

int main() {
    // Two pairs of days and the next open. Live input starts at noon on day three.
    constexpr std::int64_t first = 1'704'067'200'000;  // 2024-01-01 00:00 UTC
    constexpr int count = 9, history = 5;
    pineforge::Bar bars[count];
    for (int i = 0; i < count; ++i) {
        const double price = 100 + i;
        bars[i] = {price, price, price, price, 1, first + i * 43'200'000LL};
    }

    TwoDay batch, live;
    for (auto* host : {&batch, &live}) {
        host->set_syminfo_timezone("UTC");
        host->set_syminfo_session("24x7");
        host->set_syminfo_type("crypto");
        if (!host->set_syminfo_string("tickerid", "TEST:PAIR_CLOCK")) {
            std::fprintf(stderr, "NOT COMPARED: expected accepted symbol, got '%s'\n",
                         host->last_error().c_str());
            return 1;
        }
    }
    batch.run(bars, count, "720", "720");
    bool ok = live.stream_begin(bars, history, "720", "720");
    for (int i = history; ok && i < count; ++i) ok = live.stream_push_bar(bars[i]);
    if (ok) ok = live.stream_end(false);
    if (!ok || batch.last_run_status() || live.last_run_status()
        || !batch.last_error().empty() || !live.last_error().empty()
        || batch.reads.size() != count || live.reads.size() != count) {
        std::fprintf(stderr, "NOT COMPARED: expected %d bars each, status 0, no errors; "
                     "batch %zu %d '%s', live %zu %d '%s', stream ok %d\n", count,
                     batch.reads.size(), batch.last_run_status(), batch.last_error().c_str(),
                     live.reads.size(), live.last_run_status(), live.last_error().c_str(), ok);
        return 1;
    }
    // Both pairs have a known successor in the backtest.
    for (int i : {3, 7}) {
        if (batch.reads[i].close != bars[i].close) {
            std::fprintf(stderr, "NOT COMPARED bar %d: expected close %.17g, batch %.17g\n",
                         i, bars[i].close, batch.reads[i].close);
            return 1;
        }
    }
    for (int i = 0; i < count; ++i) {
        const auto& a = batch.reads[i];
        const auto& b = live.reads[i];
        if (a.stamp != bars[i].timestamp || b.stamp != bars[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED bar %d: expected %lld, batch %lld, live %lld\n",
                         i, static_cast<long long>(bars[i].timestamp),
                         static_cast<long long>(a.stamp), static_cast<long long>(b.stamp));
            return 1;
        }
        if (a.close != b.close) {
            std::fprintf(stderr, "2D bar %d: batch %.17g, live %.17g\n", i, a.close, b.close);
            return 1;
        }
    }
    return 0;
}
