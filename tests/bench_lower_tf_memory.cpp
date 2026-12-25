// Standalone, like bench_lower_tf_delivery. The feed belongs to the caller.
#define PINEFORGE_TEST_ALLOCATION_BYTES
#define PINEFORGE_TEST_ALLOCATION_CENSUS
#include "global_allocation_replacement.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
constexpr int charts = 10'000, children = 60;
constexpr int extra = charts * (children - 1);

struct Host final : source::PineStrategyHost {
    explicit Host(bool enabled) : request(enabled) {
        // Hold the original 1 MiB scratch budget constant across all feeds.
        // Otherwise the caller catalog can fill the shared order cache.
        auto policy = cache_policy_config();
        policy.ta_history_pages.capacity_bytes = 1024 * 1024;
        set_cache_policy(policy);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
        set_syminfo_mintick(0.125);
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (request) register_security_lower_tf_eval(0, "1", input_tf_);
    }
    template<class T> void mix(const T& value) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
        for (std::size_t i = 0; i < sizeof value; ++i)
            digest = (digest ^ bytes[i]) * 1099511628211ULL;
    }
    void mix_bar(const Bar& bar) {
        mix(bar.timestamp); mix(bar.open); mix(bar.high);
        mix(bar.low); mix(bar.close); mix(bar.volume);
    }
    void evaluate_security(int id, const Bar& bar, bool publish) override {
        const auto delivery = current_request_delivery(id);
        const int index = security_lower_tf_sub_bar_index(id);
        valid &= id == 0 && publish && index == delivered % children && delivery.caller_valid;
        mix(index); mix(delivery.requested_slot); mix(delivery.caller);
        mix_bar(bar);
        ++delivered;
    }
    void on_source_bar(const Bar& bar) override {
        ++seen;
        valid &= delivered == (request ? seen * children : 0);
        mix_bar(bar);
    }
    bool request, valid = true;
    int seen = 0, delivered = 0;
    std::uint64_t digest = 14695981039346656037ULL;
};

std::size_t measure(const char* name, bool request, bool magnifier, bool coarse,
                    std::size_t baseline, std::uint64_t expected_state, bool& ok) {
    const int count = coarse ? charts : charts * children;
    std::vector<Bar> feed(count);
    for (int i = 0; i < count; ++i) {
        const double p = 50 + (i / (coarse ? 1 : children)) % 17;
        feed[i] = {p, p + 2, p - 1, p + 1, coarse ? 60.0 : 1.0,
                   86400000LL + i * (coarse ? 3600000LL : 60000LL)};
    }
    Host host(request);
    const auto before = global_allocation::live_bytes;
    global_allocation::peak_bytes = before;
    global_allocation::recording = true;
    host.run(feed.data(), count, coarse ? "60" : "1", "60", magnifier);
    global_allocation::recording = false;
    const auto peak = global_allocation::peak_bytes - before;
    const auto delta = peak > baseline ? peak - baseline : 0;
    const std::uint64_t state = host.broker_state_hash();
    std::cout << name << " charts=" << host.seen << " delivered=" << host.delivered
              << " peak_bytes=" << peak << " extra_bytes=" << (baseline ? delta : 0)
              << " bytes_per_extra_bar="
              << (baseline ? static_cast<double>(delta) / extra : 0)
              << " digest=" << host.digest << " trades=" << host.trade_count()
              << " state=" << state << " error=" << host.last_error() << '\n';
    if (state != expected_state) {
        std::cout << "FAIL " << name << ": the state must be " << expected_state << '\n';
        ok = false;
    }
    ok &= host.valid && host.seen == charts && host.trade_count() == 0
        && host.last_error().empty() && peak > 0;
    // A completed chart must not retain even one full bar per extra input.
    if (baseline) ok &= delta < extra * sizeof(Bar);
    return peak;
}
}  // namespace

int main() {
    bool ok = true;
    // Warm shared clock and host caches outside the measured runs.
    {
        Host warm(true);
        std::vector<Bar> hour(children);
        for (int i = 0; i < children; ++i) hour[i] = {50, 52, 49, 51, 1, 86400000LL + i * 60000LL};
        warm.run(hour.data(), children, "1", "60");
        if (!warm.last_error().empty() || !warm.valid || warm.delivered != children) return 1;
    }
    // The state that each part must end in: the same numbers on x86 and on ARM.
    // expectation corrected (4 of 4 states), because the state of a script's run folds its
    // settings, its requests, its used bars and its journal in another form
    // (docs/pages/abi-stability.md, "Broker v22, consumer v14"). No order is sent here, and the
    // bars handed out are the same.
    //   chart 13667491134152511458ULL -> 1116684383507166389ULL
    //   request 12156612084367761965ULL -> 8679653828830573641ULL
    //   magnifier 17074927298261479880ULL -> 5610300833299659512ULL
    //   both 8325741035406172675ULL -> 14315693779123258037ULL
    const auto base = measure("chart", false, false, true, 0, 1116684383507166389ULL, ok);
    measure("request", true, false, false, base, 8679653828830573641ULL, ok);
    measure("magnifier", false, true, false, base, 5610300833299659512ULL, ok);
    measure("both", true, true, false, base, 14315693779123258037ULL, ok);
    return ok ? 0 : 1;
}
