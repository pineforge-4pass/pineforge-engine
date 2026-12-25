// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Close {
    const char* order;
    const char* exit;
};

struct Book final : Host {
    using Submit = void (*)(Host&);

    Book(double units, Submit submit, Submit limit) : units(units), submit(submit), limit(limit) {
        source::PineStrategyConfig config;
        config.initial_capital = 550;
        config.margin_long = config.margin_short = 50;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (limit) limit(*this);
        if (pine_bar_index() == 0) strategy_entry("lot", true, missing, missing, units);
        if (pine_bar_index() == 1 && submit) submit(*this);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        orders.resize(fill.first_trade_index + fill.closed_trade_count, fill.request().label);
    }

    double units;
    Submit submit, limit;
    std::vector<std::string> orders; // of each closed trade, as the event names it
};

// Four bars, a minute apart from `first` on: two at 100, then two at `open`.
bool check(const char* name, std::initializer_list<Close> expected,
           Book::Submit submit, Book::Submit limit = nullptr, double units = 1, double open = 90,
           std::int64_t first = 60000) {
    Book book(units, submit, limit);
    const Bar bars[] = {{100, 100, 100, 100, 1, first}, {100, 100, 100, 100, 1, first + 60000},
                        {open, open, open, open, 1, first + 120000},
                        {open, open, open, open, 1, first + 180000}};
    bool fed = book.stream_begin(bars, 1, "1", "1");
    for (int i = 1; fed && i < 4; ++i) fed = book.stream_push_bar(bars[i]);
    const bool ended = fed && book.stream_end();
    if (!ended || !book.last_error().empty() || book.closed_trade_count() != expected.size()
        || book.orders.size() != expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": fed " << fed << "/1, ended " << ended << "/1, error '"
                  << book.last_error() << "'/'', closed trades " << book.closed_trade_count()
                  << '/' << expected.size() << ", in events " << book.orders.size()
                  << '/' << expected.size() << '\n';
        return false;
    }

    std::size_t exits = 0;
    bool ok = true;
    for (int i = 0; i < book.stream_order_actions_len(); ++i) {
        const auto& action = book.stream_order_action_at(i);
        if (action.is_entry) continue;
        if (exits >= expected.size() || action.closed_trade_index != exits) {
            std::cerr << "NOT COMPARED " << name << ": exit " << exits + 1 << '/'
                      << expected.size() << ", trade index " << action.closed_trade_index
                      << '/' << exits << '\n';
            return false;
        }
        const auto& want = expected.begin()[exits++];
        const auto trade = book.get_report_trade(static_cast<int>(action.closed_trade_index));
        const auto& sent = book.orders[action.closed_trade_index];
        if (action.order_id != want.order || sent != want.order || trade.exit_id != want.exit
            || action.comment != trade.exit_comment) {
            std::cerr << "FAIL " << name << " trade " << action.closed_trade_index
                      << ": order '" << action.order_id << "'/'" << want.order
                      << "', in the event '" << sent << "'/'" << want.order
                      << "', exit '" << trade.exit_id << "'/'" << want.exit
                      << "', comment '" << action.comment << "'/'" << trade.exit_comment << "'\n";
            ok = false;
        }
    }
    if (exits != expected.size()) {
        std::cerr << "NOT COMPARED " << name << ": stream exits " << exits
                  << '/' << expected.size() << '\n';
        return false;
    }
    return ok;
}
} // namespace

// These names stand in the change log and in runner/README.md: change all three together.
int main() {
    constexpr auto position = "Close position order";
    constexpr auto drawdown = "Close Position (Max Drawdown)";
    constexpr auto loss = "Close Position (Max intraday Loss)";
    constexpr auto cap = "Close Position (Max number of filled orders in one day)";
    constexpr auto losing = "Close Position (Max consecutive loss days)";
    bool ok = check("one entry", {{"Close entry(s) order strategy.close_2", "Close entry(s) order lot"}},
        [](Host& h) { h.strategy_close("lot", "sold", missing, missing, false, 3); });
    ok &= check("half an entry", {{"Close entry(s) order strategy.close_0", "Close entry(s) order lot"}},
        [](Host& h) { h.strategy_close("lot", "", missing, 50, false, 1); }, nullptr, 4);
    // Without a name the call closes every lot. The order still has the call's own name.
    ok &= check("no name", {{"Close entry(s) order strategy.close_1", position}},
        [](Host& h) { h.strategy_close("", "", missing, missing, false, 2); });
    ok &= check("whole position", {{position, position}}, [](Host& h) { h.strategy_close_all(); });
    ok &= check("exit order", {{"stop", "stop"}},
        [](Host& h) { h.strategy_exit("stop", "lot", missing, 95); });
    // A losing turn gives the drawdown limit a new position to close.
    ok &= check("turn and drawdown", {{"turn", "turn"}, {drawdown, drawdown}},
        [](Host& h) { h.strategy_entry("turn", false, missing, missing, 1); },
        [](Host& h) { h.set_pine_risk_max_drawdown(5, false); });
    ok &= check("daily loss", {{loss, loss}}, nullptr,
        [](Host& h) { h.set_pine_risk_max_intraday_loss(5, false); });
    ok &= check("fill cap", {{cap, cap}}, nullptr,
        [](Host& h) { h.set_pine_risk_max_intraday_filled_orders(1); });
    // The third bar is the last of its day. Its loss makes the limit close at the next day's open.
    ok &= check("losing days", {{losing, losing}}, nullptr,
        [](Host& h) { h.set_pine_risk_max_cons_loss_days(1); }, 1, 90, 86400000 - 3 * 60000);
    // This limit cuts the entry from four units to two and closes nothing.
    ok &= check("position size", {}, nullptr,
        [](Host& h) { h.set_pine_risk_max_position_size(2); }, 4);
    // It gets its number, counted through the whole script, also for calls that never trade; the first one is `Margin call 0`.
    ok &= check("margin call", {{"Margin call 0", position}}, nullptr, nullptr, 10, 80);
    return ok ? 0 : 1;
}
