#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Leg {
    const char* id;
    double closed, opened;
};

class Book;
struct Row {
    const char* name;
    int held, pyramiding;
    void (*send)(Book&);
    std::vector<Leg> expected;
    int final_position;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        config.pyramiding = row.pyramiding;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void buy_order() { strategy_order("buy", true, 1); }
    void sell_order() { strategy_order("sell", false, 1); }
    void buy_entry() { strategy_entry("buy", true, omitted, omitted, 1); }
    void sell_entry() { strategy_entry("sell", false, omitted, omitted, 1); }
    using source::PineStrategyHost::strategy_close_all;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0 && row_.held != 0)
            strategy_entry("held", row_.held > 0, omitted, omitted, 1);
        if (pine_bar_index() == 1) {
            before_ = live_position_size();
            fills_.clear();
            row_.send(*this);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills_.push_back({e.ordinal, e.request().label, e.interval_index(),
                          e.cursor.point.path_phase, e.closed_units, e.opened_units});
    }

    int check() {
        const Bar bars[] = {{36, 38, 35, 37, 1, 900'000},
                            {37, 39, 36, 38, 1, 1'800'000},
                            {38, 41, 37, 39, 1, 2'700'000}};
        run(bars, 3, "15", "15");
        if (last_run_status() != 0 || !last_error().empty() ||
            script_bars_processed() != 3 || before_ != row_.held) {
            std::fprintf(stderr, "%s NOT COMPARED: status %d expected 0, error '%s' expected '', "
                         "bars %lld expected 3, position at submit %g expected %d\n",
                         row_.name, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), before_, row_.held);
            return 1;
        }
        if (fills_.size() != row_.expected.size()) {
            std::fprintf(stderr, "%s FAIL: fills %zu expected %zu; "
                         "sequence NOT COMPARED (counts differ); observed:",
                         row_.name, fills_.size(), row_.expected.size());
            for (const auto& fill : fills_)
                std::fprintf(stderr, " %s (ordinal %llu)", fill.id.c_str(),
                             static_cast<unsigned long long>(fill.ordinal));
            std::fputc('\n', stderr);
            return 1;
        }
        bool ok = true;
        const Fill* previous = nullptr;
        for (const auto& want : row_.expected) {
            const auto it = std::find_if(fills_.begin(), fills_.end(),
                [&](const Fill& fill) { return fill.id == want.id; });
            if (it == fills_.end()) {
                std::fprintf(stderr, "%s FAIL: expected one %s fill, got none; "
                             "sequence NOT COMPARED (missing fill)\n", row_.name, want.id);
                return 1;
            }
            const auto& got = *it;
            if (previous && previous->ordinal >= got.ordinal) {
                std::fprintf(stderr, "%s FAIL: expected %s before %s; observed ordinals %llu and %llu\n",
                             row_.name, previous->id.c_str(), want.id,
                             static_cast<unsigned long long>(previous->ordinal),
                             static_cast<unsigned long long>(got.ordinal));
                ok = false;
            }
            previous = &got;
            if (got.bar != 2 || got.phase != NativePathPhase::Open ||
                got.closed != want.closed || got.opened != want.opened) {
                std::fprintf(stderr, "%s FAIL %s: bar %d at open %d closed %g opened %g; "
                             "expected bar 2 at open 1 closed %g opened %g\n",
                             row_.name, want.id, got.bar, got.phase == NativePathPhase::Open,
                             got.closed, got.opened, want.closed, want.opened);
                ok = false;
            }
        }
        if (live_position_size() != row_.final_position) {
            std::fprintf(stderr, "%s FAIL: position %g expected %d\n",
                         row_.name, live_position_size(), row_.final_position);
            ok = false;
        }
        return ok ? 0 : 1;
    }

private:
    struct Fill {
        std::uint64_t ordinal;
        std::string id;
        int bar;
        NativePathPhase phase;
        double closed, opened;
    };
    const Row& row_;
    double before_ = omitted;
    std::vector<Fill> fills_;
};

void from_long(Book& b) {
    b.sell_entry();
    b.buy_entry();
    b.strategy_close_all();
}

void from_short(Book& b) {
    b.buy_entry();
    b.sell_entry();
    b.strategy_close_all();
}

const Row rows[] = {
    // Measured on TradingView with owned scripts (recording date not kept):
    // the buy opens a long and the sell closes it.
    {"order_sell_buy", 0, 1, [](Book& b) { b.sell_order(); b.buy_order(); },
        {{"buy", 0, 1}, {"sell", 1, 0}}, 0},
    // Measured on TradingView with owned scripts (recording date not kept):
    // the buy fills first at reversal size and leaves a long after the sell.
    {"entry_sell_buy", 0, 1, [](Book& b) { b.sell_entry(); b.buy_entry(); },
        {{"buy", 0, 2}, {"sell", 1, 0}}, 1},
    // Measured on TradingView with owned scripts (recording date not kept):
    // calling the buy first books the same long round trip.
    {"order_buy_sell", 0, 1, [](Book& b) { b.buy_order(); b.sell_order(); },
        {{"buy", 0, 1}, {"sell", 1, 0}}, 0},
    // Derived, not measured: the sell reverses the projected long, closing one and opening one short.
    {"entry_buy_sell", 0, 1, [](Book& b) { b.buy_entry(); b.sell_entry(); },
        {{"buy", 0, 1}, {"sell", 1, -1}}, -1},
    // Measured on TradingView with owned scripts (recording date not kept):
    // the new long fills before the sell and close_all, ending flat without a short.
    // Derived, not measured: both entries reverse one projected unit, leaving one for close_all.
    {"held_long_p1", 1, 1, from_long, {{"buy", 0, 2}, {"sell", 2, 0}, {"__close__", 1, 0}}, 0},
    {"held_long_p2", 1, 2, from_long, {{"buy", 0, 2}, {"sell", 2, 0}, {"__close__", 1, 0}}, 0},
    // Measured on TradingView with owned scripts (recording date not kept):
    // close_all buys before the sell.
    // Derived, not measured: the earlier buy turns the short, close_all adds
    // one long and the sell closes both at either cap.
    {"held_short_p1", -1, 1, from_short, {{"buy", 1, 1}, {"__close__", 0, 1}, {"sell", 2, 0}}, 0},
    {"held_short_p2", -1, 2, from_short, {{"buy", 1, 1}, {"__close__", 0, 1}, {"sell", 2, 0}}, 0},
};
}

int main(int argc, char** argv) {
    if (argc == 2) {
        for (const auto& row : rows)
            if (std::string_view(argv[1]) == row.name) return Book(row).check();
    }
    std::fprintf(stderr, "NOT COMPARED: expected one registered row, got %d arguments: %s\n",
                 argc - 1, argc > 1 ? argv[1] : "(missing)");
    return 2;
}
