#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Phase = NativePathPhase;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;

struct Fill {
    std::string label;
    int bar;
    Phase phase;
    double price, opened, closed;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(void (*send)(Book&)) : send_(send) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = 2;
        config.commission_value = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
        set_margin_call_enabled(true);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        send_(*this);
        placed_ = pending_order_count();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills_.push_back({event.request().label, event.interval_index(), event.cursor.point.path_phase,
                          event.resolved_price, event.opened_units, event.closed_units});
    }

    void play(Bar next) {
        const Bar bars[] = {{10, 10, 10, 10, 1, minute}, next};
        run(bars, 2, "1", "1");
    }

    bool refused(const char* row, std::int64_t open_time, double price) const {
        if (!ready(row, 1)) return false;
        // The order was working at the call. Verify the opening quote
        // that made it unaffordable, then check what the script can see.
        bool reached = false;
        for (const auto& event : native_events(0)) {
            if (!event.driver) continue;
            const auto& point = event.driver->coordinate;
            if (point.interval_index == 1 && point.path_phase == Phase::Open
                && point.source_price_time_ms == open_time && event.driver->raw_price == price)
                reached = true;
        }
        if (!reached) {
            std::fprintf(stderr, "%s NOT COMPARED: expected open %g at %lld, no such quote\n",
                         row, price, static_cast<long long>(open_time));
            return false;
        }
        if (fills_.empty() && trade_count() == 0
            && live_position_size() == 0 && pending_order_count() == 0) return true;
        std::fprintf(stderr, "%s FAIL: after open %g fills %zu/0 "
                     "closed trades %d/0 position %g/0 pending %d/0\n", row, price,
                     fills_.size(), trade_count(), live_position_size(), pending_order_count());
        return false;
    }

    bool filled(const char* row, std::initializer_list<Fill> orders, std::size_t following = 0) const {
        if (!ready(row, static_cast<int>(orders.size()))) return false;
        if (fills_.size() != orders.size() + following) {
            std::fprintf(stderr, "%s FAIL: fills %zu/%zu; fill details NOT COMPARED\n",
                         row, fills_.size(), orders.size() + following);
            return false;
        }
        auto it = fills_.cbegin();
        for (const auto& want : orders) {
            const auto& got = *it++;
            if (got.label == want.label && got.bar == want.bar && got.phase == want.phase
                && got.price == want.price && got.opened == want.opened && got.closed == want.closed)
                continue;
            std::fprintf(stderr, "%s FAIL: order %s/%s bar %d/%d phase %d/%d price %g/%g "
                         "opened %g/%g closed %g/%g\n", row, got.label.c_str(), want.label.c_str(),
                         got.bar, want.bar, int(got.phase), int(want.phase), got.price, want.price,
                         got.opened, want.opened, got.closed, want.closed);
            return false;
        }
        return true;
    }

    bool filled_then_called(const char* row, std::initializer_list<Fill> orders) const {
        if (!filled(row, orders, 1)) return false;
        const auto& last = fills_.back();
        // Rule 21c: the first order is Margin call 0.
        constexpr char order_id[] = "Margin call 0";
        if (last.label == order_id && last.bar == 1
            && last.opened == 0 && last.closed > 0) return true;
        std::fprintf(stderr, "%s FAIL: last fill %s/%s bar %d/1 opened %g/0 closed %g/positive\n",
                     row, last.label.c_str(), order_id, last.bar, last.opened, last.closed);
        return false;
    }

private:
    bool ready(const char* row, int orders) const {
        if (!last_run_status() && last_error().empty() && script_bars_processed() == 2
            && placed_ == orders) return true;
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/2 "
                     "pending at call %d/%d\n", row, last_run_status(), last_error().c_str(),
                     static_cast<long long>(script_bars_processed()), placed_, orders);
        return false;
    }

    void (*send_)(Book&);
    int placed_ = -1;
    std::vector<Fill> fills_;
};

// Recorded: on TradingView a small bar opening above a waiting sell limit
// midway through a chart bar refuses the sale. The sizes are derived:
// nine fit at the limit but not at that small bar's open.
bool small_open() {
    Book b([](Book& book) { book.strategy_entry("entry", false, 11, na, 9); });
    // A ten-minute chart uses one-minute bars. Only the sixth open
    // of the second chart bar gaps through the limit. A surviving order
    // would fill at the affordable limit on the following minute.
    Bar bars[20];
    for (int i = 0; i < 20; ++i) {
        const double price = i == 15 ? 12 : i == 16 ? 11 : 10;
        bars[i] = {price, price, price, price, 1, (10 + i) * minute};
    }
    b.run(bars, 20, "1", "10", true);
    return b.refused("small open", bars[15].timestamp, 12);
}

void stop_limit(Book& b) { b.strategy_entry("entry", true, 12, 10, 10); }

// Recorded: on TradingView a buy stop at the close with a higher limit
// is refused when the next open lies between them. The sizes are derived.
bool between() {
    Book b(stop_limit);
    b.play({11, 16, 9, 10, 1, 2 * minute});
    return b.refused("open between stop and limit", 2 * minute, 11);
}

// Recorded: on TradingView the same order after an open above the limit
// fills whole on the way down, then gets a margin call. The sizes are derived.
bool through_limit() {
    Book b(stop_limit);
    b.play({15, 16, 9, 10, 1, 2 * minute});
    return b.filled_then_called("through limit", {{"entry", 1, Phase::Low, 12, 10, 0}});
}

// Recorded on TradingView: a stop the calling close had passed, skipped by
// the next open, is tested at its level on the way, not at that open;
// the sizes are derived.
bool skipped_open() {
    // Seven units cost 91 at the level, but 105 at the skipped open.
    Book b([](Book& book) { book.strategy_entry("entry", false, na, 13, 7); });
    b.play({15, 16, 12, 12, 1, 2 * minute});
    return b.filled("skipped open", {{"entry", 1, Phase::Low, 13, -7, 0}});
}

void sell_pair(Book& b) {
    b.strategy_entry("lower", false, na, 13, 10);
    b.strategy_entry("higher", false, na, 14, 10);
}

void resting_sell_pair(Book& b) {
    b.strategy_entry("lower", false, na, 8, 10);
    b.strategy_entry("higher", false, na, 9, 10);
}

// Recorded: on TradingView two sell stops below the calling close each
// have the whole budget. Both fill at their levels on the way down,
// then a margin call follows on that bar. The sizes are derived.
bool through_pair() {
    Book b(resting_sell_pair);
    b.play({10, 11, 7, 7, 1, 2 * minute});
    return b.filled_then_called("through pair", {{"higher", 1, Phase::Low, 9, -10, 0},
                                                 {"lower", 1, Phase::Low, 8, -10, 0}});
}

// Recorded: on TradingView two orders at one open each have the full
// budget of the sending close. Both fill before a call. The sizes are derived.
bool opening_pair() {
    Book b(sell_pair);
    b.play({10, 11, 9, 10, 1, 2 * minute});
    return b.filled_then_called("opening pair", {{"lower", 1, Phase::Open, 10, -10, 0},
                                                 {"higher", 1, Phase::Open, 10, -10, 0}});
}
} // namespace

int main() {
    bool ok = small_open();
    ok &= between();
    ok &= through_limit();
    ok &= skipped_open();
    ok &= through_pair();
    ok &= opening_pair();
    return ok ? 0 : 1;
}
