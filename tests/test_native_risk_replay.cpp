// The risk limits of a run that a fresh host replays, as a batch and as a
// stream cut at any bar. The native engine page says that a percent limit is
// resolved against its own basis at the moment of the test, and that a stream
// records the trades and the equity of a batch. So every replay has the same
// limits in force at the same bar: 15 % of the peak and 10 % of the equity the
// day opened with.

#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;
using Kind = no::RiskLimitKind;

struct RiskBook final : Host {
    std::vector<NativeRiskState> ledger;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        ledger.push_back(native_risk_state());
        if (calculations == 1) put(*this, tx(100));
    }
};

// Three bars a day, one price each. The hundred units bought at 100 make the
// equity 100000 + 100 * (price - 100).
struct ExpectedBar {
    double price, peak, day_open;
    std::optional<Kind> block;
};
const ExpectedBar expected[] = {
    {100, 100000, 100000, {}},
    {200, 110000, 100000, {}},
    {300, 120000, 100000, {}},
    {300, 120000, 120000, {}},
    // Down 11000 today. The first day's limit of 10000 is no longer in force.
    {190, 120000, 120000, {}},
    // Down 13000 today, past this day's limit of 12000.
    {170, 120000, 120000, Kind::MaxIntradayLoss},
    {170, 120000, 107000, {}},
    // Down 17000 from the peak. At the start the limit was 15000.
    {130, 120000, 107000, {}},
    // Down 19000 from the peak, past 18000.
    {110, 120000, 107000, Kind::MaxDrawdown},
};

std::vector<Bar> eight_hour_bars() {
    std::vector<Bar> bars;
    for (const auto& row : expected) {
        const auto time = T + static_cast<std::int64_t>(bars.size()) * 480 * 60'000;
        bars.push_back({row.price, row.price, row.price, row.price, 1, time});
    }
    return bars;
}

void apply_spec(RiskBook& host) {
    auto s = spec("risk-replay");
    s.input_tf = s.script_tf = "480";
    s.initial_capital = 100000;
    s.risk.emplace();
    s.risk->max_drawdown = NativeLossLimit{15, true};
    s.risk->max_intraday_loss = NativeLossLimit{10, true};
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
}

void check_limits(const RiskBook& host) {
    completed(host);
    REQUIRE(host.ledger.size() == std::size(expected));
    for (std::size_t i = 0; i < host.ledger.size(); ++i) {
        const auto& state = host.ledger[i];
        near(state.peak_equity, expected[i].peak);
        near(state.day_open_equity, expected[i].day_open);
        CHECK(state.blocked == expected[i].block.has_value());
        CHECK(state.reason == expected[i].block);
    }
    const auto breaches = events<no::NativeRiskEvent>(host);
    REQUIRE(breaches.size() == 2);
    CHECK(breaches[0].kind == Kind::MaxIntradayLoss);
    near(breaches[0].limit, 12000);
    near(breaches[0].observed, 13000);
    CHECK(breaches[1].kind == Kind::MaxDrawdown);
    near(breaches[1].limit, 18000);
    near(breaches[1].observed, 19000);
}

void replay_as_batch() {
    const auto bars = eight_hour_bars();
    RiskBook host;
    apply_spec(host);
    host.run(bars.data(), static_cast<int>(bars.size()));
    check_limits(host);
}

void replay_as_stream(std::size_t warmup) {
    const auto bars = eight_hour_bars();
    RiskBook host;
    apply_spec(host);
    REQUIRE(host.stream_begin(bars.data(), static_cast<int>(warmup), "480", "480"));
    for (std::size_t i = warmup; i < bars.size(); ++i) REQUIRE(host.stream_push_bar(bars[i]));
    CHECK(host.stream_end(false));
    check_limits(host);
}

}  // namespace

int main() {
    test("batch", replay_as_batch);
    for (std::size_t warmup = 1; warmup < std::size(expected); ++warmup) {
        const auto name = "stream after " + std::to_string(warmup) + " bars";
        test(name.c_str(), [warmup] { replay_as_stream(warmup); });
    }
    std::printf("test_native_risk_replay: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
