#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

// A host that edits a closed trade names it with native_closed_rows_amended.
// When its profit stays the same, the other closed trades aren't read again,
// however many there are. When it changes, the account has the new sums.

namespace {
using namespace pineforge;

class Host final : public NativeStrategyHost {
public:
    std::size_t trades() const { return trades_.size(); }
    std::uint64_t lookups() const { return trades_.read_cache_stats().lookup_probe_count; }

    void edit_last(double profit, const char* comment) {
        const auto last = trades_.size() - 1;
        trades_.modify(last, [&](Trade& trade) {
            trade.pnl += profit;
            trade.exit_comment = comment;
        });
        native_closed_rows_amended(last);
    }

    // The account's sums are those of a walk over the trades, to the last bit.
    bool account_agrees() const {
        internal::ProfitSums walk;
        for (const Trade& trade : trades_) walk.add(trade.pnl);
        const auto account = closed_profit_sums();
        return std::memcmp(&walk, &account, sizeof walk) == 0;
    }

private:
    // One trade every two bars.
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bars_++ % 2 == 0) submit_market({order_action::Transact{1.1}, "in", ""});
        else submit_market({execution::Flatten{}, "out", ""});
    }
    std::size_t bars_ = 0;
};

bool check(std::size_t trades) {
    NativeRunSpec spec;
    spec.identity = {"amended-trades", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "TEST:AMENDED";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 100000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 0.05;
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < 2 * trades + 1; ++i) {
        const double open = 100 + static_cast<double>(i * i % 700) / 100;
        bars.push_back({open, open + 1, open - 1, open, 1,
                        INT64_C(1704067200000) + 60'000 * static_cast<std::int64_t>(i)});
    }
    Host host;
    if (host.configure_native(spec).status == NativeSetupStatus::Applied)
        host.run(bars.data(), static_cast<int>(bars.size()));
    if (host.trades() != trades || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED: expected " << trades << " trades and no error, got " << host.trades()
                  << " trades, '" << host.last_error() << "'\n";
        return false;
    }
    host.edit_last(0, "first");
    const auto before = host.lookups();
    host.edit_last(0, "second");
    const auto reads = host.lookups() - before;
    bool agrees = host.account_agrees();
    host.edit_last(0.1, "third");
    agrees = host.account_agrees() && agrees;

    // The edit and the renewed total look the trade up four times each at most.
    constexpr std::uint64_t most = 8;
    if (reads > 0 && reads <= most && agrees) return true;
    std::cerr << "FAIL: expected 1 to " << most << " lookups for one edit after " << trades
              << " trades and the account's sums equal to a walk, got " << reads << " lookups, sums "
              << (agrees ? "equal" : "different") << '\n';
    return false;
}
}  // namespace

int main() {
    const bool small = check(200), large = check(800);
    return small && large ? 0 : 1;
}
