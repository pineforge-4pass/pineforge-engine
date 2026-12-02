// Issue #1189, the control: a constant-tick run with no price-banded tick
// table is the run it was before the table existed.
//
// The strategy and the feed are the two flat stop-entry controls of
// tests/test_issue_1141_held_stop_entry.cpp (rows rk1 and rk2, bar magnifier
// off, tick 0.01): one stop entry from flat with a 400-tick loss exit. Their
// trades are pinned there and repeated here. This file calls nothing the
// table added, so it builds on the commit before the table and on the commit
// with it.
//
// It prints the trade list, a digest of its bytes, the net profit and the
// broker state hash, one line each, and the runner compares the printed text
// of the two builds byte for byte. The digest is not pinned as a literal: it
// is computed by this binary on each build, and the pull request says how the
// two outputs are compared.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kCapital = 1000000.0;
constexpr double kTick = 0.01;
constexpr double kStopDistance = 8.0;
constexpr double kLossTicks = 400.0;
constexpr double kLossDistance = kLossTicks * kTick;
constexpr std::int64_t kStart = 1775088000000LL; // 2026-04-02 00:00 UTC
constexpr std::int64_t kStep = 900000LL;         // 15m bars

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

Bar mk(int i, double o, double h, double l, double cl) {
    return Bar{o, h, l, cl, 1000.0, kStart + static_cast<std::int64_t>(i) * kStep};
}

struct Case {
    const char* tag;
    bool is_long;
    double base_price;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = false;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(kTick);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == previous_) return;
        previous_ = i;
        const std::string tag = c_.tag;
        const double dir = c_.is_long ? 1.0 : -1.0;
        const double stop_px = c_.base_price + dir * kStopDistance;
        if (i == 0) {
            strategy_entry(tag + "-stop", c_.is_long, kNaN, stop_px);
            strategy_exit(tag + "-x", tag + "-stop", kNaN, kNaN, kNaN, kNaN, kNaN,
                          100.0, {}, kNaN, {}, kNaN, kLossTicks);
        } else if (i == 2) {
            strategy_close_all();
        } else if (i == 3) {
            strategy_cancel_all();
        }
    }

    std::uint64_t hash_now() { return static_cast<std::uint64_t>(broker_state_hash()); }
    double profit_now() const { return net_profit(); }

    Case c_;
    int previous_ = -1;
};

std::vector<Bar> bars_for(const Case& c) {
    const double base = c.base_price;
    const double dir = c.is_long ? 1.0 : -1.0;
    const double stop_px = base + dir * kStopDistance;
    const double loss_px = stop_px - dir * kLossDistance;
    const double end_px = loss_px + (c.is_long ? 0.5 : -0.5);
    const Bar fill_bar = c.is_long
        ? mk(1, stop_px - 3.0, stop_px, stop_px - 3.5, stop_px - 0.5)
        : mk(1, stop_px + 3.0, stop_px + 3.5, stop_px, stop_px + 0.5);
    const Bar exit_bar = c.is_long
        ? mk(2, stop_px - 0.5, stop_px, loss_px, end_px)
        : mk(2, stop_px + 0.5, loss_px, stop_px, end_px);
    return {
        mk(0, base, base + 1.0, base - 1.0, base),
        fill_bar,
        exit_bar,
        mk(3, end_px, end_px + 0.5, end_px - 0.5, end_px),
    };
}

// FNV-1a over a canonical byte spelling of the trade list.
struct Digest {
    std::uint64_t h = 1469598103934665603ULL;
    void bytes(const void* p, std::size_t n) {
        const unsigned char* c = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ULL; }
    }
    void u(std::uint64_t v) { bytes(&v, sizeof v); }
    void d(double v) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof bits);
        u(bits);
    }
    void s(const std::string& v) { u(v.size()); bytes(v.data(), v.size()); }
};

unsigned long long bits_of(double v) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    return static_cast<unsigned long long>(bits);
}

int run_case(const Case& c) {
    const std::vector<Bar> bars = bars_for(c);
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        std::printf("NOT COMPARED %s: status=%d error='%s'\n", c.tag, host.last_run_status(),
                    host.last_error().c_str());
        return 2;
    }
    const std::string tag = c.tag;
    const double dir = c.is_long ? 1.0 : -1.0;
    const double stop_px = c.base_price + dir * kStopDistance;
    const double loss_px = stop_px - dir * kLossDistance;

    Digest digest;
    digest.u(host.closed_trade_count());
    for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
        const Trade got = host.get_trade(static_cast<int>(idx));
        digest.s(got.entry_id);
        digest.s(got.exit_id);
        digest.u(got.is_long ? 1U : 0U);
        digest.d(got.qty);
        digest.u(static_cast<std::uint64_t>(static_cast<std::int64_t>(got.entry_bar_index)));
        digest.u(static_cast<std::uint64_t>(static_cast<std::int64_t>(got.exit_bar_index)));
        digest.d(got.entry_price);
        digest.d(got.exit_price);
        digest.u(got.exit_from_bracket ? 1U : 0U);
        digest.u(got.open_at_end ? 1U : 0U);
        std::printf("CONTROL-TRADE %s [%zu] entry=%s@bar%d:%016llx exit=%s@bar%d:%016llx "
                    "side=%s qty=%016llx bracket=%d open_at_end=%d\n",
                    c.tag, idx, got.entry_id.c_str(), got.entry_bar_index,
                    bits_of(got.entry_price), got.exit_id.c_str(), got.exit_bar_index,
                    bits_of(got.exit_price), got.is_long ? "long" : "short", bits_of(got.qty),
                    got.exit_from_bracket ? 1 : 0, got.open_at_end ? 1 : 0);
    }
    const double profit = host.profit_now();
    std::printf("CONTROL-DIGEST %s %016llx\n", c.tag,
                static_cast<unsigned long long>(digest.h));
    std::printf("CONTROL-NET-PROFIT %s %016llx\n", c.tag, bits_of(profit));
    std::printf("CONTROL-STATE-HASH %s %016llx\n", c.tag,
                static_cast<unsigned long long>(host.hash_now()));

    // The trades tests/test_issue_1141_held_stop_entry.cpp pins for rk1 / rk2.
    bool ok = host.closed_trade_count() == 1;
    if (ok) {
        const Trade got = host.get_trade(0);
        ok = got.entry_id == tag + "-stop" && got.exit_id == tag + "-x"
            && got.is_long == c.is_long && near(got.qty, 1.0) && got.entry_bar_index == 1
            && got.exit_bar_index == 2 && near(got.entry_price, stop_px)
            && near(got.exit_price, loss_px) && got.exit_from_bracket && !got.open_at_end;
    }
    std::printf("%s %s constant-tick-control: trades=%zu (expected 1) entry %.2f exit %.2f\n",
                ok ? "PASS" : "FAIL", c.tag, host.closed_trade_count(), stop_px, loss_px);
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"rk1", false, 2058.0},
        {"rk2", true, 2047.0},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
