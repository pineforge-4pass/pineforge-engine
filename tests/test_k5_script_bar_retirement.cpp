// Compare pending orders, trades and equity across repeated script-bar runs.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1736121600000LL;

void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

struct Fold {
    std::uint64_t h = 1469598103934665603ULL;
    void bytes(const void* data, std::size_t size) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) { h ^= p[i]; h *= 1099511628211ULL; }
    }
    void u(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            const auto byte = static_cast<unsigned char>(value >> (i * 8));
            bytes(&byte, 1);
        }
    }
    void i(std::int64_t value) { u(static_cast<std::uint64_t>(value)); }
    void d(double value) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &value, sizeof bits);
        u(bits);
    }
    void s(const std::string& value) { u(value.size()); bytes(value.data(), value.size()); }
};

struct Path {
    const char* name;
    bool split;
    bool magnifier;
    bool sparse;
};

std::vector<Bar> make_bars(int script_bars, const Path& path) {
    std::vector<Bar> bars;
    const int ratio = path.split ? 15 : 1;
    for (int script = 0; script < script_bars; ++script) {
        // Vary the number of contributors and leave whole missing intervals:
        // script indices cannot be recovered by dividing an input slot by 15.
        const int bucket = script + (path.sparse ? script / 7 : 0);
        for (int minute = 0; minute < ratio; ++minute) {
            if (path.sparse && minute > 0 && minute < ratio - 1
                && (minute + script) % 3 == 0) continue;
            const double price = 100.0 + (script % 5) * 0.25;
            bars.push_back({price, price + 1.0, price - 1.0, price, 1000.0,
                            kStart + (bucket * ratio + minute) * 60000LL});
        }
    }
    return bars;
}

class K5Host final : public source::PineStrategyHost {
public:
    K5Host(bool reference, bool trade, bool coof)
        : reference_(reference), trade_(trade) {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.calc_on_order_fills = coof;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }

    int callbacks = 0;
    int signals = 0;
    int split_coordinates = 0;
    std::vector<std::uint64_t> transcript;

    void on_source_bar(const Bar&) override {
        const int script = pine_bar_index();
        const auto point = current_execution_point();
        require(point.has_value(), "fixture has no native decision point");
        require(point->decision.coordinate.interval_index == script,
                "fixture script index differs from the native coordinate");
        ++callbacks;
        transcript.push_back(observe());
        if (last_signal_ == script) return; // COOF may revisit the same script bar.
        require(script == last_signal_ + 1, "fixture skipped a script-bar callback");
        last_signal_ = script;
        ++signals;
        if (point->decision.coordinate.input_interval_index != script) ++split_coordinates;

        if (trade_) {
            // Real fills with a reused entry id and raw transaction id.
            if (script % 8 == 0) strategy_entry("L", true, kNa, kNa, 1.0);
            if (script % 8 == 2) strategy_close("L");
            if (script % 8 == 4) strategy_order("raw", true, 1.0);
            if (script % 8 == 6) strategy_order("raw", false, 1.0);
        } else {
            require(script == 0 || parked_only(),
                    "a previous cancellation or the working root was lost");
            // A working root must survive well beyond K5's two-bar window.
            if (script == 0) strategy_order("parked", true, 1.0, 1.0);
            strategy_entry("cancel-entry", true, 50.0, kNa, 1.0);
            // order() flushes preceding source entries before submitting itself.
            strategy_order("cancel-order", true, 1.0, 50.0);
            require(contains("cancel-entry") && contains("cancel-order"),
                    "expected both cancellation targets in the pending view");
            strategy_cancel("cancel-entry");
            strategy_cancel("cancel-order");
            require(parked_only(), "only the parked order should remain");
        }
        transcript.push_back(observe());
    }

    void hash_host_extension(BrokerStateHashSink& sink) const override {
        source::PineStrategyHost::hash_host_extension(sink);
        sink.s("cr150-l19f/v1");
        sink.i(reference_); sink.i(trade_); sink.i(last_signal_);
        // Counters/transcript only observe the run; they never drive commands.
    }

    std::uint64_t finish() {
        Fold f;
        f.u(observe());
        f.i(trade_count());
        for (int i = 0; i < trade_count(); ++i) {
            const Trade& t = get_trade(i);
            f.i(t.entry_time); f.i(t.exit_time); f.d(t.entry_price); f.d(t.exit_price);
            f.d(t.qty); f.d(t.pnl); f.d(t.pnl_pct); f.u(t.is_long);
            f.i(t.entry_bar_index); f.i(t.exit_bar_index); f.s(t.entry_id);
            f.s(t.entry_comment); f.s(t.exit_comment); f.s(t.exit_id);
            f.u(t.exit_from_bracket); f.d(t.max_runup); f.d(t.max_drawdown);
            f.d(t.commission); f.u(t.entry_incarnation); f.u(t.open_at_end);
            f.i(static_cast<std::int64_t>(t.close_cause));
        }
        f.u(equity_curve_.size());
        for (const auto& point : equity_curve_) {
            f.i(point.time_ms); f.d(point.equity); f.d(point.open_profit);
        }
        return f.h;
    }

private:
    bool contains(const char* id) const {
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            require(view.copy_v1(i, &row) == 0, "pending row read failed");
            if (std::strcmp(row.id, id) == 0) return true;
        }
        return false;
    }
    bool parked_only() const {
        return pending_order_count() == 1 && contains("parked");
    }

    std::uint64_t observe() {
        Fold f;
        f.i(pine_bar_index()); f.d(live_position_size());
        f.d(position_avg_price()); f.d(live_current_equity()); f.i(trade_count());
        auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(this));
        const int pending = strategy_pending_orders_len(handle);
        require(pending >= 0, "pending projection failed");
        f.i(pending);
        for (int i = 0; i < pending; ++i) {
            pf_pending_order_v1_t row;
            std::memset(&row, 0, sizeof row);
            require(strategy_pending_order_get(handle, i, &row, sizeof row) == 0,
                    "pending row read failed");
            f.bytes(&row, sizeof row);
        }
        return f.h;
    }

    bool reference_;
    bool trade_;
    int last_signal_ = -1;
};

struct Outcome {
    std::vector<std::uint64_t> transcript;
    std::uint64_t final = 0;
    int trades = 0;
};

Outcome run_case(const Path& path, int scripts, bool reference, bool trade, bool coof = false) {
    const auto bars = make_bars(scripts, path);
    K5Host host(reference, trade, coof);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", path.split ? "15" : "1",
             path.magnifier, 4, MagnifierDistribution::ENDPOINTS);
    require(host.last_error().empty(), std::string(path.name) + ": " + host.last_error());
    require(host.signals == scripts && host.callbacks >= scripts,
            "fixture did not cover its script-bar population");
    require(!path.split || host.split_coordinates > scripts / 2,
            "split fixture never separated input and script indices");
    if (trade) require(host.trade_count() > 0, "differential fixture produced no closed trades");
    else require(host.trade_count() == 0 && host.pending_order_count() == 1,
                 "cancelled requests filled or the old working root was lost");
    Outcome out;
    out.final = host.finish();
    out.transcript = std::move(host.transcript);
    out.trades = host.trade_count();
    return out;
}

void compare(const Outcome& actual, const Outcome& reference) {
    require(actual.transcript == reference.transcript && actual.final == reference.final
                && actual.trades == reference.trades,
            "retirement changed pending orders, position, equity or closed trades");
}
} // namespace

int main() {
    try {
        for (const Path& path : {
                 Path{"aligned", false, false, false},
                 Path{"aggregate", true, false, false},
                 Path{"magnifier", true, true, false},
                 Path{"sparse-aggregate", true, false, true},
                 Path{"sparse-magnifier", true, true, true}}) {
            run_case(path, 24, false, false);
            const auto large = run_case(path, 96, false, false);
            const auto retained = run_case(path, 96, true, false);
            compare(large, retained);
            for (const bool coof : {false, true}) {
                compare(run_case(path, 32, false, true, coof),
                        run_case(path, 32, true, true, coof));
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "K5 script-bar retirement: %s\n", error.what());
        return 1;
    }
}
