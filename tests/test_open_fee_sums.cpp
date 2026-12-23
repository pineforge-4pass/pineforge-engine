#include "../src/source/order_link_run.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

// A script reads the entry fees of its open lots from a total that is kept from
// fill to fill. After every step of a random run each value made from it equals,
// to the last bit, the one from a fresh walk over the lots: after a fill that
// opens, adds, cuts, ends or turns, after a saved run that comes back, and in
// another run on the same object.

namespace pineforge::source {
struct OrderLinkTest {
    static void resume(OrderLink& link) { link.restore(link.snapshot()); }
};
}  // namespace pineforge::source

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Form {
    const char* name;
    CommissionType kind;
    double fee;
    double middle;     // of the prices
    bool by_id;        // a close ends the lots of its id, not the oldest ones
    bool every_fill;   // the script runs after each fill as well
    bool stream;       // bar by bar, with saved runs between them
};

// Without a fee a fill below zero still books one: minus zero.
constexpr Form forms[] = {
    {"percent, oldest lots first", CommissionType::PERCENT, 0.137, 100, false, false, false},
    {"percent, lots by id, after each fill", CommissionType::PERCENT, 0.137, 100, true, true, false},
    {"cash a unit, lots by id, as a stream", CommissionType::CASH_PER_CONTRACT, 0.0137, 100, true, false, true},
    {"cash an order, oldest lots first, as a stream", CommissionType::CASH_PER_ORDER, 1.37, 100, false, false, true},
    {"no fee, prices around zero", CommissionType::PERCENT, 0, 0, false, false, false},
};

class Host final : public source::PineStrategyHost {
public:
    Host(const Form& form, unsigned seed) : form_(form), seed_(seed), random_(seed) {
        source::PineStrategyConfig config;
        config.pyramiding = 12;
        config.commission_type = static_cast<int>(form.kind);
        config.commission_value = form.fee;
        config.close_entries_rule_any = form.by_id;
        config.calc_on_order_fills = form.every_fill;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.01);
    }

    std::size_t compared = 0, wrong = 0, added = 0, cut = 0, turned = 0, not_the_oldest = 0;
    std::size_t resumed = 0, minus_zero = 0;

    bool play(int count) {
        const auto bars = tape(count);
        if (!form_.stream) {
            run(bars.data(), count);
            compare("the end of the run");
            return last_error().empty();
        }
        if (!stream_begin(bars.data(), 1, "1", "1")) return false;
        for (int i = 1; i < count; ++i) {
            if (random_() % 4 == 0) {
                source::OrderLinkTest::resume(link_);
                compare("a saved run that came back");
                ++resumed;
            }
            if (!stream_push_bar(bars[static_cast<std::size_t>(i)])) return false;
        }
        return stream_end() && last_error().empty();
    }

private:
    std::vector<Bar> tape(int count) {
        const auto cents = [this](unsigned below) { return static_cast<double>(random_() % below) / 100; };
        std::vector<Bar> bars;
        double open = form_.middle;
        for (int i = 0; i < count; ++i) {
            const double close = form_.middle - 10 + cents(2000);
            const double high = std::max(open, close) + cents(100);
            const double low = std::min(open, close) - cents(100);
            bars.push_back({open, high, low, close, 1, INT64_C(1700000000000) + INT64_C(60000) * i});
            open = close;
        }
        return bars;
    }

    void equal(const char* step, const char* value, double kept, double walked) {
        ++compared;
        if (std::memcmp(&kept, &walked, sizeof kept) == 0 || wrong++ != 0) return;
        std::cerr << "FAIL " << form_.name << ", seed " << seed_ << ", bar " << pine_bar_index() << ", after " << step
                  << ": " << value << " with " << pyramid_entries_.size() << " open lots: expected " << std::hexfloat
                  << walked << ", got " << kept << std::defaultfloat << '\n';
    }

    void compare(const char* step) {
        double fees = 0;
        for (const auto& lot : pyramid_entries_) fees += lot.entry_fee(lot.qty);
        const double loss = fees - closed_profit_sums().losses;
        equal(step, "strategy.netprofit", net_profit(), BacktestEngine::net_profit() - fees);
        equal(step, "strategy.equity", current_equity(), BacktestEngine::current_equity() - fees);
        equal(step, "strategy.grossloss", gross_loss(), loss);
        equal(step, "strategy.grossloss_percent", grossloss_percent(), loss / initial_capital_ * 100);
        const double price = form_.middle + 3.07, rate = 1.17;
        equal(step, "the equity of strategy.default_entry_qty()", marked_equity_at(price, rate),
              BacktestEngine::marked_equity_at(price, rate));
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        compare("a fill");
        const std::uint64_t oldest = pyramid_entries_.empty() ? 0 : pyramid_entries_.front().entry_incarnation;
        const bool closed = event.closed_units != 0, opened = event.opened_units != 0;
        if (closed && opened) ++turned;
        else if (opened && pyramid_entries_.size() > 1) ++added;
        else if (closed && !pyramid_entries_.empty()) {
            ++cut;
            if (oldest == oldest_ && pyramid_entries_.size() < lots_) ++not_the_oldest;
        }
        oldest_ = oldest;
        lots_ = pyramid_entries_.size();
        if (open_entry_fee_total_ == 0 && std::signbit(open_entry_fee_total_)) ++minus_zero;
    }

    void on_source_bar(const Bar& bar) override {
        compare("a new bar");
        const auto call = random_() % 12;
        const std::string lot(1, static_cast<char>('a' + random_() % 5));
        const double units = static_cast<double>(1 + random_() % 400) / 100;
        const bool side = signed_position_size() >= 0;
        if (call < 6) strategy_entry(lot, side, missing, missing, units);
        if (call == 6) strategy_close(lot, {}, missing, 50);
        if (call == 7) strategy_close(lot);
        if (call == 8)
            strategy_exit("out " + lot, lot, bar.close + 2, bar.close - 2, missing, missing, missing, missing, {}, 1);
        if (call == 9) strategy_order("other side", !side, units);
        if (call == 10 && random_() % 4 == 0) strategy_entry(lot, !side, missing, missing, units);
        if (call == 11 && random_() % 4 == 0) strategy_close_all();
    }

    const Form& form_;
    const unsigned seed_;
    std::mt19937 random_;
    std::uint64_t oldest_ = 0;
    std::size_t lots_ = 0;
};

bool check(const Form& form, unsigned seed) {
    constexpr int bars = 400;
    Host host(form, seed);
    bool ran = host.play(bars);
    if (!form.stream) ran = ran && host.play(bars);
    ran = ran && host.compared > 5 * bars && host.added > 50 && host.cut > 20 && host.turned > 0;
    if (form.by_id) ran = ran && host.not_the_oldest > 5;
    if (form.stream) ran = ran && host.resumed > 50;
    if (form.fee == 0) ran = ran && host.minus_zero > 5;
    if (ran) return host.wrong == 0;
    std::cerr << "NOT COMPARED " << form.name << ", seed " << seed << ": " << host.compared << " comparisons, "
              << host.added << " lots added, " << host.cut << " cuts, " << host.not_the_oldest
              << " of a younger lot, " << host.turned << " turns, " << host.resumed << " saved runs, "
              << host.minus_zero << " fees of minus zero, '" << host.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& form : forms) ok = check(form, 1) && ok;
    return ok ? 0 : 1;
}
