// A turn ends the old lot's exits. A call waiting for another opening
// survives the turn and gets its prices when that opening fills.
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace reversal_gate_fixture {
using namespace pineforge;
namespace no = pineforge::native_order;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr double kCapital = 1000000.0;
constexpr std::int64_t kStart = 1736121600000LL;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class T> void bits(std::string& out, const T& value) {
    out.append(reinterpret_cast<const char*>(&value), sizeof value);
}
void text(std::string& out, const std::string& value) {
    bits(out, value.size());
    out += value;
}

// Serialize values, never addresses or the padding of a Trade/string.
// This is the report_image contract used by test_id_adapter_storage.
std::string report_image(const BacktestEngine& host) {
    ReportC report{};
    host.fill_report(&report);
    struct Release {
        ReportC& report;
        ~Release() { BacktestEngine::free_report(&report); }
    } release{report};
    std::string out;
    bits(out, report.total_trades); bits(out, report.trades_len);
    bits(out, report.net_profit);
    bits(out, report.input_bars_processed); bits(out, report.script_bars_processed);
    bits(out, report.security_feeds_total); bits(out, report.security_eval_complete_total);
    bits(out, report.security_eval_partial_total); bits(out, report.magnifier_sub_bars_total);
    bits(out, report.magnifier_sample_ticks_total); bits(out, report.input_tf_seconds);
    bits(out, report.script_tf_seconds); bits(out, report.script_tf_ratio);
    bits(out, report.needs_aggregation); bits(out, report.bar_magnifier_enabled);
    bits(out, report.metrics);
    for (int i = 0; i < report.trades_len; ++i) {
        const auto& t = report.trades[i];
        bits(out, t.entry_time); bits(out, t.exit_time);
        bits(out, t.entry_price); bits(out, t.exit_price); bits(out, t.pnl); bits(out, t.pnl_pct);
        bits(out, t.is_long); bits(out, t.max_runup); bits(out, t.max_drawdown);
        bits(out, t.qty); bits(out, t.commission);
        bits(out, t.entry_bar_index); bits(out, t.exit_bar_index); bits(out, t.open_at_end);
    }
    bits(out, report.security_diag_len);
    for (int i = 0; i < report.security_diag_len; ++i) {
        const auto& row = report.security_diag[i];
        bits(out, row.sec_id); bits(out, row.feed_count);
        bits(out, row.eval_complete_count); bits(out, row.eval_partial_count);
    }
    bits(out, report.trace_names_len);
    for (int i = 0; i < report.trace_names_len; ++i) text(out, report.trace_names[i]);
    bits(out, report.trace_len);
    for (int i = 0; i < report.trace_len; ++i) {
        const auto& row = report.trace[i];
        bits(out, row.timestamp); bits(out, row.bar_index);
        bits(out, row.name_id); bits(out, row.value);
    }
    bits(out, report.equity_curve_len);
    for (std::int64_t i = 0; i < report.equity_curve_len; ++i) bits(out, report.equity_curve[i]);
    bits(out, report.broker_state_hash_len);
    for (std::int64_t i = 0; i < report.broker_state_hash_len; ++i)
        bits(out, report.broker_state_hash[i]);
    bits(out, host.report_trade_count());
    for (int i = 0; i < host.report_trade_count(); ++i) {
        const auto row = host.get_report_trade(i);
        text(out, row.entry_id); text(out, row.exit_id);
        text(out, row.entry_comment); text(out, row.exit_comment);
        bits(out, row.entry_incarnation); bits(out, row.exit_from_bracket); bits(out, row.close_cause);
    }
    return out;
}

std::vector<Bar> tape(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1000.0, kStart + i * 60000LL});
    return bars;
}
std::string id_for(int i) { return "reversal-owner-" + std::to_string(i); }

class Host : public source::PineStrategyHost {
public:
    explicit Host(bool coof = false) {
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = coof;
        config.margin_long = config.margin_short = 0.0;
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_broker_state_hash_recording(true);
    }
    // The existing recording-hash witness's portability seam: compare the
    // native broker and source extension while fixing the tzdata execution hash.
    std::uint64_t broker_state_hash_projection() const override {
        return broker_state_hash_from_execution_hash(0x5eed1234abcd0398ULL);
    }
    void enter(const std::string& id, bool is_long) {
        strategy_entry(id, is_long, kNa, kNa, 1.0);
        reads.push_back(broker_state_hash_projection());
    }
    bool pending(const char* id, pf_pending_order_v1_t* copied = nullptr) const {
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            require(view.copy_v1(i, &row) == 0, "copy the public pending projection");
            if (std::string(row.id) == id) {
                if (copied) *copied = row;
                return true;
            }
        }
        return false;
    }
    std::vector<std::uint64_t> reads;
    std::uint64_t reversals = 0;
protected:
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                const NativeDecisionContext&) override {
        if (event.closed_units > 0.0 && event.opened_units != 0.0) ++reversals;
        reads.push_back(broker_state_hash_projection());
    }
};

class DenseHost final : public Host {
public:
    explicit DenseHost(bool fixed_ids) : fixed_ids_(fixed_ids) {}
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        enter(id_for(fixed_ids_ ? i % 2 : i), i % 2 == 0);
    }
private:
    bool fixed_ids_;
};

struct Result {
    std::string report;
    std::vector<std::uint64_t> reads;
    std::uint64_t final_hash = 0, reversals = 0;
};

Result run(Host& host, const std::vector<Bar>& bars) {
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_run_status() == 0 && host.last_error().empty(), host.last_error().c_str());
    return {report_image(host), host.reads, host.broker_state_hash_projection(), host.reversals};
}

void same_result(const Result& actual, const Result& replay) {
    require(actual.report == replay.report && actual.reads == replay.reads
            && actual.final_hash == replay.final_hash && actual.reversals == replay.reversals,
            "replay must reproduce every trade, report, equity sample and broker hash");
}

void check_dense_trades(const DenseHost& host, int n, bool fixed_ids) {
    // One unit opens at each 100 close. Each following opposite unit closes
    // its predecessor at 100 and opens one new unit: N-1 closed trades,
    // zero realized P&L, zero fees, and unchanged equity.
    require(host.trade_count() == n - 1 && host.reversals == static_cast<std::uint64_t>(n - 1),
            "the public market tape reverses once per bar after the first");
    for (int i = 0; i < host.trade_count(); ++i) {
        const auto row = host.get_trade(i);
        require(row.entry_id == id_for(fixed_ids ? i % 2 : i)
                && row.exit_id == id_for(fixed_ids ? (i + 1) % 2 : i + 1)
                && row.entry_bar_index == i && row.exit_bar_index == i + 1
                && row.entry_time == kStart + i * 60000LL
                && row.exit_time == kStart + (i + 1) * 60000LL
                && row.entry_price == 100.0 && row.exit_price == 100.0 && row.qty == 1.0
                && row.pnl == 0.0 && row.commission == 0.0 && !row.open_at_end
                && row.is_long == (i % 2 == 0) && !row.exit_from_bracket,
                "the hand-worked reversing trade rows are exact");
    }
    ReportC report{};
    host.fill_report(&report);
    struct Release {
        ReportC& report;
        ~Release() { BacktestEngine::free_report(&report); }
    } release{report};
    require(report.net_profit == 0.0 && report.equity_curve_len > 0
            && report.broker_state_hash_len > 0, "record equity and hashes through the public report");
    for (std::int64_t i = 0; i < report.equity_curve_len; ++i)
        require(report.equity_curve[i].equity == kCapital
                && report.equity_curve[i].open_profit == 0.0,
                "zero-P&L tape keeps every equity sample unchanged");
}

void growth() {
    for (const int n : {128, 256}) {
        const auto bars = tape(n);
        for (bool fixed_ids : {false, true}) {
            DenseHost candidate(fixed_ids), replay(fixed_ids);
            const auto actual = run(candidate, bars);
            const auto repeated = run(replay, bars);
            check_dense_trades(candidate, n, fixed_ids);
            check_dense_trades(replay, n, fixed_ids);
            same_result(actual, repeated);
            require(actual.reads.size() == 2U * n, "one entry and one applied fill per bar");
            std::printf("bars=%d fixed_ids=%d reversals=%llu\n", n, fixed_ids,
                static_cast<unsigned long long>(actual.reversals));
        }
    }
}

enum class OwnerCase { Live, Empty, Coof, Anchored, PendingBound };
constexpr int kPrefix = 64;

const char* owner_case_name(OwnerCase which) {
    switch (which) {
    case OwnerCase::Live: return "Live";
    case OwnerCase::Empty: return "Empty";
    case OwnerCase::Coof: return "Coof";
    case OwnerCase::Anchored: return "Anchored";
    case OwnerCase::PendingBound: return "PendingBound";
    }
    return "unknown";
}

std::string owner_case_id(OwnerCase which) {
    if (which == OwnerCase::Empty) return {};
    if (which == OwnerCase::Anchored) return "anchored-parent";
    if (which == OwnerCase::PendingBound) return "bound-parent";
    return id_for(kPrefix - 1);
}

class OwnerHost final : public Host {
public:
    explicit OwnerHost(OwnerCase which) : Host(which == OwnerCase::Coof), which_(which) {}
    void check_waiting_exit() const {
        const auto id = owner_case_id(which_);
        pf_pending_order_v1_t parent{}, exit{};
        require(pending(id.c_str(), &parent) && !parent.is_long && parent.qty == 2.0
                && pending("owner-exit", &exit) && exit.from_entry == id
                && std::isnan(exit.qty) && pending_order_count() == 2,
                "the sell and its exit wait together without a covered lot");
        if (which_ == OwnerCase::Anchored) {
            require(parent.stop_price == 50.0 && exit.loss_ticks == 400.0
                    && std::isnan(exit.stop_price) && !anchored_filled,
                    "the loss distance waits for the opening price");
        } else {
            require(parent.limit_price == 150.0 && exit.limit_price == 50.0
                    && exit.stop_price == 200.0 && !bound_filled,
                    "both absolute prices wait for the sell limit");
        }
    }
    void check_bound_exit() const {
        const auto& view = pending_intent_view();
        require(view.size() == 2, "the filled sell has two working prices");
        bool limit = false, stop = false;
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            require(view.copy_v1(i, &row) == 0 && std::strcmp(row.id, "owner-exit") == 0
                    && std::strcmp(row.from_entry, "bound-parent") == 0
                    && row.is_long && row.qty == 1.0, "each leg covers the new short");
            limit |= row.limit_price == 50.0 && std::isnan(row.stop_price);
            stop |= row.stop_price == 200.0 && std::isnan(row.limit_price);
        }
        require(limit && stop, "the new short has its limit and stop");
    }
    void reverse_after_owner() {
        owner_seen = true;
        enter("after-owner", true);
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        // Recorded on TradingView 2026-12-13: a fill on the bar's last piece
        // brings no calculation of its own; the bar has one calculation, its
        // closing one.
        if (which_ == OwnerCase::Coof && i == kPrefix) {
            previous_ = i;
            ++coof_callbacks;
            if (!coof_issued) {
                require(coof_parent_filled, "the COOF producer follows the resting parent's fill");
                strategy_exit("owner-exit", id_for(kPrefix - 1), kNa, 150.0);
                coof_issued = true;
            }
            reads.push_back(broker_state_hash_projection());
            return;
        }
        if (i == previous_) return;
        previous_ = i;
        if (i < kPrefix) {
            const auto id = which_ == OwnerCase::Empty && i == kPrefix - 1
                ? std::string{} : id_for(i);
            if (which_ == OwnerCase::Coof && i == kPrefix - 1) {
                // On the next high-first bar: O100 -> H100.5 -> L99
                // activates the stop, then C100 reaches its sell limit.
                // The preceding long has already filled, so this explicit
                // priced entry is sized as a reversal when it is placed.
                strategy_entry(id_for(kPrefix - 1), false, 100.0, 99.0, 1.0);
            } else {
                // Place the resting sell while the long is still held.
                // It gets two units and leaves the book for the market turn.
                if (i == kPrefix - 1 && which_ == OwnerCase::Anchored) {
                    strategy_entry("anchored-parent", false, kNa, 50.0, 1.0);
                    strategy_exit("owner-exit", "anchored-parent", kNa, kNa, kNa, kNa, kNa,
                                  100.0, {}, kNa, {}, kNa, 400.0);
                }
                if (i == kPrefix - 1 && which_ == OwnerCase::PendingBound) {
                    strategy_entry("bound-parent", false, 150.0, kNa, 1.0);
                    strategy_exit("owner-exit", "bound-parent", 50.0, 200.0);
                }
                enter(id, i % 2 == 0);
            }
        } else if (i == kPrefix) {
            if (which_ == OwnerCase::Live || which_ == OwnerCase::Empty)
                strategy_exit("owner-exit",
                    which_ == OwnerCase::Empty ? std::string{} : id_for(kPrefix - 1),
                    kNa, 150.0);
            if (which_ == OwnerCase::Anchored || which_ == OwnerCase::PendingBound) {
                check_waiting_exit();
                reverse_after_owner();
            }
        } else if (i == kPrefix + 1 && !owner_seen) {
            // The prior bar staged the exit; this callback is the first
            // observation point before the opposite entry is issued.
            pf_pending_order_v1_t exit{};
            require(pending("owner-exit", &exit) && exit.from_entry == owner_case_id(which_)
                    && exit.stop_price == 150.0 && exit.is_long && exit.qty == 1.0,
                    "the stop covers the short before the reversal");
            reverse_after_owner();
        } else if (i == kPrefix + 1) {
            check_waiting_exit();
        } else if (i == kPrefix + 2 && which_ == OwnerCase::PendingBound) {
            require(bound_filled && !pending("bound-parent"), "the sell limit filled");
            check_bound_exit();
            enter("after-bound-fill", true);
        }
        reads.push_back(broker_state_hash_projection());
    }
    bool owner_seen = false;
    bool coof_parent_filled = false, coof_issued = false;
    bool anchored_filled = false, bound_filled = false;
    int bound_close_fills = 0;
    int coof_callbacks = 0;
protected:
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                const NativeDecisionContext& context) override {
        Host::on_native_applied_event(event, context);
        if (which_ == OwnerCase::Coof && event.request().label == id_for(kPrefix - 1)
            && event.opened_units != 0.0) {
            coof_parent_filled = true;
            require(context.script_bar_open_ms == kStart + kPrefix * 60000LL
                    && context.coordinate.path_phase == NativePathPhase::Close
                    && context.coordinate.provenance != NativePriceProvenance::Calculation
                    && context.coordinate.provenance != NativePriceProvenance::AfterCalculationClose
                    && event.opened_units == -1.0 && event.closed_units == 1.0
                    && event.resolved_price == 100.0,
                    "the COOF parent reverses at the path Close before POOC calculation");
        }
        if (event.request().label == "anchored-parent" && event.opened_units != 0.0)
            anchored_filled = true;
        if (event.request().label == "bound-parent" && event.opened_units != 0.0) {
            bound_filled = true;
            require(context.script_bar_open_ms == kStart + (kPrefix + 2) * 60000LL
                    && context.coordinate.path_phase == NativePathPhase::High
                    && event.opened_units == -1.0 && event.closed_units == 1.0
                    && event.resolved_price == 150.0,
                    "the pending-bound parent reverses at 150 on the high path");
            check_bound_exit();
        }
        if (event.request().label == "after-owner" && event.closed_units > 0.0) {
            require(owner_seen, "the reversal follows the observed exit");
            const bool waiting = which_ == OwnerCase::Anchored || which_ == OwnerCase::PendingBound;
            const int bar = waiting ? kPrefix : kPrefix + 1;
            require(context.script_bar_open_ms == kStart + bar * 60000LL
                    && event.opened_units == 1.0 && event.closed_units == 1.0
                    && event.resolved_price == 100.0,
                    "the first reversal closes one short and opens one long");
            if (waiting) check_waiting_exit();
            else require(!pending("owner-exit"), "the closed short lost its stop");
        }
        if (event.request().label == "after-bound-fill" && event.closed_units > 0.0) {
            ++bound_close_fills;
            require(!pending("owner-exit"), "the second reversal ends both prices");
            const auto at_signal_close = [](const NativeDecisionContext& at,
                                            const no::ExecutionAppliedEvent& fill) {
                return at.script_bar_open_ms == kStart + (kPrefix + 2) * 60000LL
                    && at.coordinate.path_phase == NativePathPhase::Close
                    && fill.cursor.point.provenance == NativePriceProvenance::AfterCalculationClose
                    && fill.opened_units == 1.0 && fill.closed_units == 1.0
                    && fill.resolved_price == 150.0;
            };
            require(at_signal_close(context, event),
                    "the second reversal fills at 150 on the close after calculation");
            auto high = context;
            high.coordinate.path_phase = NativePathPhase::High;
            auto path_close = event;
            path_close.cursor.point.provenance = NativePriceProvenance::Confirmed;
            std::string accepted;
            if (at_signal_close(high, event)) accepted += " high phase;";
            if (at_signal_close(context, path_close)) accepted += " close before calculation;";
            if (!accepted.empty())
                throw std::runtime_error("second reversal accepted changed fill:" + accepted);
        }
    }
private:
    OwnerCase which_;
    int previous_ = -1;
};

void owners() {
    for (const auto which : {OwnerCase::Live, OwnerCase::Empty, OwnerCase::Coof,
                            OwnerCase::Anchored, OwnerCase::PendingBound}) {
        auto bars = tape(kPrefix + 5);
        if (which == OwnerCase::Coof)
            bars[kPrefix].high = 100.5; // High first; the stop-limit fills on Low -> Close.
        if (which == OwnerCase::PendingBound) {
            // The parent is still working on bar 65. On bar 66 it fills on
            // the high path; the source callback reverses it at the close.
            bars[kPrefix + 2].high = 151.0;
            bars[kPrefix + 2].low = 99.0;
            bars[kPrefix + 2].close = 150.0;
            for (int i = kPrefix + 3; i < static_cast<int>(bars.size()); ++i) {
                bars[i].open = bars[i].close = 150.0;
                bars[i].high = 151.0; bars[i].low = 149.0;
            }
        }
        std::printf("exit owner: %s\n", owner_case_name(which));
        OwnerHost candidate(which), replay(which);
        const auto actual = run(candidate, bars);
        same_result(actual, run(replay, bars));
        for (const auto* host : {&candidate, &replay}) {
            require(which != OwnerCase::PendingBound || host->bound_close_fills == 1,
                    "expected one applied second reversal after the binding fill");
            require(which != OwnerCase::Coof
                    || (host->coof_parent_filled && host->coof_issued
                        && host->owner_seen && host->coof_callbacks == 1),
                    "the COOF parent's bar has one calculation and it issued the exit");
            require(host->owner_seen && host->live_position_size() == 1.0,
                    "the final reversal leaves one long");
            require(host->bound_filled == (which == OwnerCase::PendingBound),
                    "only the waiting limit reaches its price");
            if (which == OwnerCase::Anchored) host->check_waiting_exit();
            else require(host->pending_order_count() == 0, "no old exit outlives its lot");
            // 64 prefix entries give 63 closes; after-owner gives the 64th.
            // PendingBound adds two reversals (the 150 fill, then its close).
            require(host->trade_count() == kPrefix + (which == OwnerCase::PendingBound ? 2 : 0),
                    "owner fixtures keep the hand-worked public closed-trade count");
            for (int i = 0; i < host->trade_count(); ++i)
                require(!host->get_trade(i).exit_from_bracket,
                        "no cancelled far exit becomes a later bracket trade");
        }
    }
}
} // namespace reversal_gate_fixture

int main(int argc, char** argv) {
    try {
        const bool all = argc == 1;
        const bool only_growth = argc == 2 && std::string(argv[1]) == "--growth";
        const bool only_owners = argc == 2 && std::string(argv[1]) == "--owners";
        if (!all && !only_growth && !only_owners) {
            std::fputs("expected --growth, --owners, or no arguments\n", stderr);
            return 2;
        }
        if (all || only_growth) reversal_gate_fixture::growth();
        if (all || only_owners) reversal_gate_fixture::owners();
        std::puts("reversal exit owner gate: OK");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
