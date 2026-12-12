#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;
constexpr double kMissing = std::numeric_limits<double>::quiet_NaN();
constexpr double units = 20;
constexpr double called = 4;

class Book final : public source::PineStrategyHost {
public:
    using Script = void (*)(Book&, int);

    Book(double capital, double fee, Script script) : script_(script) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.pyramiding = 2;
        config.margin_long = 0;
        config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        script_(*this, pine_bar_index());
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label == "short") {
            closed_by_entry = fill.closed_units;
            opened_by_entry = fill.opened_units;
        }
    }

    bool completed(const char* row, int bars) const {
        if (last_run_status() == 0 && last_error().empty() && script_bars_processed() == bars)
            return true;
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d\n",
                     row, last_run_status(), last_error().c_str(),
                     static_cast<long long>(script_bars_processed()), bars);
        return false;
    }

    double closed_by_entry = kMissing, opened_by_entry = kMissing;

private:
    Script script_;
};

// Derived from the rule (the opening margin check precedes a stop reached
// later on the path), on synthetic bars.
bool opening(const char* row, Book& book, int first) {
    const Bar bars[] = {
        {102, 102, 102, 102, 1, 900'000},
        {102, 102, 102, 102, 1, 1'800'000},
        {100, 104, 99, 101, 1, 2'700'000},
    };
    book.run(bars, 3, "15", "15");
    if (!book.completed(row, 3)) return false;
    if (book.closed_by_entry != first || book.opened_by_entry != -units) {
        std::fprintf(stderr, "%s NOT COMPARED: entry closed %g/%d and opened %g/%g\n",
                     row, book.closed_by_entry, first, book.opened_by_entry, -units);
        return false;
    }
    if (book.trade_count() != first + 2) {
        std::fprintf(stderr, "%s FAIL: closed rows %d/%d; call and stop NOT COMPARED\n",
                     row, book.trade_count(), first + 2);
        return false;
    }
    const auto call = book.get_trade(first);
    const auto stop = book.get_trade(first + 1);
    const auto short_at_open = [](const Trade& t) {
        return !t.is_long && t.entry_id == "short" && t.entry_bar_index == 2
            && t.entry_price == 100 && t.exit_bar_index == 2;
    };
    if (short_at_open(call) && short_at_open(stop) && call.exit_comment == "Margin call"
        && call.exit_price == 100 && call.qty == called && stop.exit_id == "protect"
        && stop.exit_price == 103 && stop.qty == units - called && book.live_position_size() == 0)
        return true;
    std::fprintf(stderr, "%s FAIL: expected short at 100, call 4 at 100 then protect 16 at 103, "
                 "flat; got '%s' %g at %g then '%s' %g at %g, position %g\n",
                 row, call.exit_comment.c_str(), call.qty, call.exit_price, stop.exit_id.c_str(),
                 stop.qty, stop.exit_price, book.live_position_size());
    return false;
}

bool reversal() {
    // The seed costs 160 and the turn costs 160. The seed loses 2.
    // 2210 - 320 - 2 = 1888 against 2000: four times one whole unit.
    Book book(2210, 160, [](Book& b, int i) {
        if (i == 0) b.strategy_entry("seed", true, kMissing, kMissing, 1);
        if (i == 1) {
            b.strategy_entry("short", false, kMissing, kMissing, units);
            b.strategy_exit("protect", "short", kMissing, 103);
        }
    });
    return opening("reversal at the open", book, 1);
}

bool gap() {
    // The sell stop rests below 102. The gap sells at 100, not 101.
    // 2060 - 180 = 1880 against 2000: four times one whole unit.
    Book book(2060, 180, [](Book& b, int i) {
        if (i == 1) {
            b.strategy_entry("short", false, kMissing, 101, units);
            b.strategy_exit("protect", "short", kMissing, 103);
        }
    });
    return opening("stop gapped from flat", book, 0);
}

} // namespace

int main() {
    const bool turn = reversal();
    if (turn) std::puts("reversal at the open PASS");
    const bool stop = gap();
    if (stop) std::puts("stop gapped from flat PASS");
    return turn && stop ? 0 : 1;
}
