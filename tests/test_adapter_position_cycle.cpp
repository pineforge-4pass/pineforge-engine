#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <variant>

namespace {
using namespace pineforge;
namespace no = native_order;

enum class Case { Flat, Queued, SmallLot };
// A held size is a whole number of 0.00000001 units (docs/order-machine.md :632-:633),
// so one step of one such unit is the smallest lot a quantity step can hold.
constexpr double small_lot = 0.00000001;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

class Script final : public source::PineStrategyHost {
public:
    explicit Script(Case test) : test_(test) {
        source::PineStrategyConfig cfg;
        cfg.pyramiding = 4;
        cfg.margin_long = cfg.margin_short = 0;
        configure_pine_strategy(cfg);
        set_syminfo_mintick(1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", test == Case::SmallLot ? small_lot : 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (test_ == Case::Flat) {
            if (bar == 0) strategy_order("open", true, 1);
            if (bar == 1 && require("first open lot", native_open_lots(missing).size(), 1))
                strategy_order("close", false, 1);
            if (bar == 2 && require("closed trade", closed_trade_count(), 1)
                && require("lots after close", native_open_lots(missing).size(), 0))
                measure("flat-order", 0);
        } else if (test_ == Case::Queued) {
            if (bar == 0) {
                // Queue the turns with the opening. A tie visits the
                // low before the high (derived from rule 1, not measured).
                strategy_order("first", true, 1);
                strategy_order("turn", false, 2, missing, 99);
                strategy_order("back", true, 2, missing, 101);
                require("three orders at signal", pending_order_count(), 3);
                if (!require("notifications inside calculation", notifications_, 0)) return;
            }
            if (bar == 1 && require("delivered fills", notifications_, 3)
                && require("closed lots", closed_trade_count(), 2))
                measure_live("back", 1);
        } else {
            if (bar == 0) strategy_order("small", true, small_lot);
            if (bar == 1 && require("small opening settled", small_cycle_ > 0, true)
                && require("one step is a lot", live_position_size() == small_lot, true))
                strategy_close("small");
            if (bar == 2 && require("flat after close", live_position_size() == 0, true)
                && require("one step closed", trade_count() == 1 && get_trade(0).qty == small_lot, true))
                strategy_order("next", true, 1);
            if (bar == 3 && require("fresh cycle after small close",
                                    position_cycle_seq() > small_cycle_, true))
                // 1 is exactly 100,000,000 whole steps of small_lot by its decimal digits.
                measure_live("next", 1.0);
        }
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        ++notifications_;
        if (test_ == Case::Queued && fill.request().label == "turn") {
            require("first turn at the low", fill.resolved_price == 99, true);
            measure_live("turn", -1);
        }
        if (fill.request().label == "small" && fill.opened_units == small_lot)
            small_cycle_ = fill.cycle_after;
    }

    int result() {
        if (!last_error().empty() || last_run_status() != 0) {
            std::fprintf(stderr, "NOT COMPARED: expected a completed run; status %d, error %s\n",
                         last_run_status(), last_error().c_str());
            return 1;
        }
        require("book observations", observed_, test_ == Case::Queued ? 2 : 1);
        return failed_ ? 1 : 0;
    }

private:
    bool require(const char* fact, std::int64_t got, std::int64_t want) {
        if (got == want) return true;
        std::fprintf(stderr, "NOT COMPARED: %s: expected %lld, got %lld\n",
                     fact, static_cast<long long>(want), static_cast<long long>(got));
        failed_ = true;
        return false;
    }

    void measure_live(const char* label, double units) {
        const auto lots = native_open_lots(missing);
        if (!require("open lot", lots.size(), 1)) return;
        ++observed_;
        const auto& lot = lots.front();
        if (lot.entry_label != label || lot.signed_units != units || lot.cycle <= previous_cycle_) {
            std::fprintf(stderr, "FAIL %s: got %s %g/%g cycle %lld expected >%lld\n",
                         label, lot.entry_label.c_str(), lot.signed_units, units,
                         static_cast<long long>(lot.cycle), static_cast<long long>(previous_cycle_));
            failed_ = true;
        }
        previous_cycle_ = lot.cycle;
    }

    void measure(const char* label, std::int64_t expected) {
        // A resting buy below this entire feed cannot fill during the read.
        strategy_order(label, true, 1, 50);
        const auto& pending = pending_intent_view();
        int found = 0;
        std::int64_t actual = -1;
        for (int i = 0; i < pending.size(); ++i) {
            pf_pending_order_v1_t row{};
            if (!require("read pending order", pending.copy_v1(i, &row), 0)) return;
            if (std::strcmp(row.id, label) != 0) continue;
            ++found;
            actual = row.created_position_cycle_seq;
        }
        if (!require("named resting order", found, 1)) return;
        ++observed_;
        if (actual != expected) {
            std::fprintf(stderr, "FAIL %s: placement cycle %lld; lot book cycle %lld\n",
                         label, static_cast<long long>(actual), static_cast<long long>(expected));
            failed_ = true;
        }
    }

    Case test_;
    int notifications_ = 0;
    int observed_ = 0;
    std::int64_t small_cycle_ = 0;
    std::int64_t previous_cycle_ = 0;
    bool failed_ = false;
};
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string name(argv[1]);
    if (name != "flat" && name != "queued" && name != "small") return 2;
    Script host(name == "flat" ? Case::Flat : name == "queued" ? Case::Queued : Case::SmallLot);
    const std::array<pineforge::Bar, 4> bars{{
        {100, 101, 99, 100, 10, 0}, {100, 101, 99, 100, 10, 60000},
        {100, 101, 99, 100, 10, 120000}, {100, 101, 99, 100, 10, 180000}
    }};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    return host.result();
}
