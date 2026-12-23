#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

// A host that edits a closed trade names it with native_closed_rows_amended.
// When its profit stays the same, the other closed trades aren't read again,
// however many there are. When it changes, the report has the new sum, also
// without the name, and the account keeps what its fills have booked.

namespace {
using namespace pineforge;

NativeRunSpec settings(double fee) {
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
    spec.fee_value = fee;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    return spec;
}

class Host final : public NativeStrategyHost {
public:
    std::size_t trades() const { return trades_.size(); }
    std::uint64_t lookups() const { return trades_.read_cache_stats().lookup_probe_count; }
    internal::ProfitSums account() const { return closed_profit_sums(); }

    void edit_last(double profit, const char* comment) {
        const auto last = trades_.size() - 1;
        trades_.modify(last, [&](Trade& trade) {
            trade.pnl += profit;
            trade.exit_comment = comment;
        });
        native_closed_rows_amended(last);
    }

    // The report's net profit is that of a walk over the trades, to the last bit.
    bool report_agrees() const {
        double walked = 0;
        for (const Trade& trade : trades_) walked += trade.pnl;
        ReportC report{};
        fill_report(&report);
        const double shown = report.net_profit, measured = report.metrics.all.net_profit;
        free_report(&report);
        return std::memcmp(&shown, &walked, sizeof walked) == 0
            && std::memcmp(&measured, &walked, sizeof walked) == 0;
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
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < 2 * trades + 1; ++i) {
        const double open = 100 + static_cast<double>(i * i % 700) / 100;
        bars.push_back({open, open + 1, open - 1, open, 1,
                        INT64_C(1704067200000) + 60'000 * static_cast<std::int64_t>(i)});
    }
    Host host;
    if (host.configure_native(settings(0.05)).status == NativeSetupStatus::Applied)
        host.run(bars.data(), static_cast<int>(bars.size()));
    if (host.trades() != trades || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED: expected " << trades << " trades and no error, got " << host.trades()
                  << " trades, '" << host.last_error() << "'\n";
        return false;
    }
    const auto booked = host.account();
    host.edit_last(0, "first");
    const auto before = host.lookups();
    host.edit_last(0, "second");
    const auto reads = host.lookups() - before;
    bool agrees = host.report_agrees();
    host.edit_last(0.1, "third");
    agrees = host.report_agrees() && agrees;
    // expectation corrected: the sums of the edited rows -> what the fills have
    // booked, because "the account keeps what its fills have booked"
    // (docs/pages/native-engine.md, on the closed rows), as in 1.16.0.
    const auto after = host.account();
    const bool kept = after.gains == booked.gains && after.losses == booked.losses
        && after.net() == booked.net();

    // The edit and the renewed total look the trade up four times each at most.
    constexpr std::uint64_t most = 8;
    if (reads > 0 && reads <= most && agrees && kept) return true;
    std::cerr << "FAIL: expected 1 to " << most << " lookups for one edit after " << trades
              << " trades, the report's sum equal to a walk and the account's sums as booked, got "
              << reads << " lookups, the report " << (agrees ? "equal" : "different")
              << ", the account " << (kept ? "as booked" : "changed") << '\n';
    return false;
}

// Bought at 100 and sold at 108, 50 units win 400. The program takes 100 off
// that trade's profit inside the notice of the fill, where no name is asked for.
class Editor final : public NativeStrategyHost {
public:
    explicit Editor(bool names) : names_(names) {}
    double net() const { return net_profit(); }
    double gains() const { return gross_profit(); }
    double mean() const { return avg_trade(); }

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        ++bars_;
        if (bars_ == 1) submit_market({order_action::Transact{50}, "in", ""});
        if (bars_ == 2) submit_market({execution::Flatten{}, "out", ""});
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent& event,
                           const NativeDecisionContext&) override {
        if (event.closed_trade_count == 0) return;
        trades_.modify(event.first_trade_index, [](Trade& trade) { trade.pnl -= 100; });
        if (names_) native_closed_rows_amended(event.first_trade_index);
    }
    bool names_;
    int bars_ = 0;
};

bool edited_profit(bool names) {
    std::vector<Bar> bars;
    for (const double price : {100.0, 100.0, 108.0, 108.0})
        bars.push_back({price, price, price, price, 1,
                        INT64_C(1704067200000) + 60'000 * static_cast<std::int64_t>(bars.size())});
    Editor host(names);
    if (host.configure_native(settings(0)).status == NativeSetupStatus::Applied)
        host.run(bars.data(), static_cast<int>(bars.size()));
    ReportC report{};
    host.fill_report(&report);
    const double got[]{host.net(), host.gains(), host.mean(), report.net_profit,
                       report.metrics.all.net_profit, report.metrics.all.commission_paid};
    const int rows = report.trades_len;
    BacktestEngine::free_report(&report);
    const char* const title = names ? "named" : "not named";
    if (rows != 1 || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << title << ": expected one trade and no error, got " << rows
                  << " trades, '" << host.last_error() << "'\n";
        return false;
    }
    // The program reads its account: net, gains and mean. The report adds up its
    // rows, and the fees it shows are those of the rows.
    constexpr double expected[]{400, 400, 400, 300, 300, 0};
    bool same = true;
    for (std::size_t i = 0; i < 6; ++i) same = got[i] == expected[i] && same;
    if (same) return true;
    std::cerr << "FAIL " << title << ": expected 400 400 400 300 300 0, got";
    for (const double value : got) std::cerr << ' ' << value;
    std::cerr << '\n';
    return false;
}
}  // namespace

int main() {
    const bool small = check(200), large = check(800);
    const bool named = edited_profit(true), quiet = edited_profit(false);
    return small && large && named && quiet ? 0 : 1;
}
