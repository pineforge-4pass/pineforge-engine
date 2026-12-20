#include "native_htf_subscriptions_fixture.hpp"
#include <pineforge/ta.hpp>

namespace {
using namespace pineforge;

struct Host final : NativeStrategyHost {
    ta::SMA average{2};
    double value = na<double>();
    struct Read {
        double close, mean;
        std::int64_t delivered;
    };
    std::vector<Read> reads;

    void evaluate_security(int, const Bar& bar, bool) override {
        value = average.compute(bar.close);
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& ctx) override {
        reads.push_back({bar.close, value, ctx.delivered_at_ms});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};
}  // namespace

int main() {
    Host host;
    auto spec = l6_fixture::base_spec("15", "15", "bucket-order");
    NativeTimeframeSubscription request;
    request.tf = "30";
    spec.subscriptions.push_back(request);
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "NOT COMPARED: expected setup Applied, got %d\n", int(setup.status));
        return 1;
    }
    const auto start = l6_fixture::utc_ms(2024, 1, 1);
    const auto at = [start](int slot, double c) {
        return Bar{c, c, c, c, 1, start + slot * l6_fixture::kQuarter};
    };
    // Slot 7 reveals the unfinished bucket from slot 2 and ends its own.
    const Bar bars[] = {at(0, 110), at(1, 120), at(2, 130), at(7, 90), at(8, 80)};
    host.run(bars, 5, "15", "15");
    const auto& r = host.reads;
    if (!host.last_error().empty() || r.size() != 3) {
        std::fprintf(stderr, "NOT COMPARED: expected 3 deliveries without error, got %zu, '%s'\n",
                     r.size(), host.last_error().c_str());
        return 1;
    }
    if (r[0].close != 120 || r[1].close != 130 || r[2].close != 90
        || r[1].delivered != bars[3].timestamp || r[2].delivered != bars[3].timestamp) {
        std::fprintf(stderr, "NOT COMPARED: expected 120 then 130,90 at %lld; got %g,%g,%g at %lld,%lld\n",
                     (long long)bars[3].timestamp, r[0].close, r[1].close, r[2].close,
                     (long long)r[1].delivered, (long long)r[2].delivered);
        return 1;
    }
    if (r[1].mean == 125 && r[2].mean == 110) return 0;
    std::fprintf(stderr, "FAIL: expected successive means 125,110; got %g,%g\n",
                 r[1].mean, r[2].mean);
    return 1;
}
