#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

// The account numbers its margin calls, "from `Margin call 0`" on (docs/order-machine.md). A script can give an exit
// that very name, and it stays an exit like any other: a call that has taken a part of the position doesn't use up the
// script's exit, and the script can still change its price.
//
// A short of three units at 100 with a capital of 301. The next bar opens at 102, and the account buys back one unit
// there, as recorded on TradingView. The exit that takes the other two is called again behind it, at another price.
// It has to do the same under each name. The exit had no more say over the lot when it had the name of the call.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double far_limit = 90, near_limit = 95;
constexpr int call_bar = 2, exit_bar = 3;

enum class Calls { again_at_another_price, on_every_bar, first_behind_the_call };
constexpr const char* named(Calls calls) {
    return calls == Calls::again_at_another_price ? "called again at another price"
        : calls == Calls::on_every_bar ? "called on every bar" : "first called behind the margin call";
}

struct Script final : source::PineStrategyHost {
    const std::string id, from;  // of the exit; without the second one it is for the whole position
    const Calls calls;

    Script(std::string name, std::string entry, Calls when)
        : id(std::move(name)), from(std::move(entry)), calls(when) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 301;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1.0);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("S", false);
        const bool behind = bar >= call_bar;
        const bool sends = calls == Calls::on_every_bar || bar == call_bar
            || (bar == 0 && calls == Calls::again_at_another_price);
        if (sends) strategy_exit(id, from, behind ? near_limit : far_limit, none);
    }
};

struct Row {
    std::string id, comment;
    double units, price;
    int bar;
};
std::string words(const Row& row) {
    return std::to_string(static_cast<int>(row.units)) + " units at " + std::to_string(row.price) + " on bar "
        + std::to_string(row.bar) + " by '" + row.id + "' with the comment '" + row.comment + "'";
}

bool check(const std::string& id, const std::string& from, Calls calls) {
    const Bar bars[]{{100, 100, 100, 100, 1, 15 * minute},
                     {100, 100, 99, 99, 1, 30 * minute},
                     {102, 102, 99, 99, 1, 45 * minute},
                     {98, 98, 94, 97, 1, 60 * minute},
                     {97, 97, 97, 97, 1, 75 * minute}};
    Script script(id, from, calls);
    script.run(bars, static_cast<int>(std::size(bars)), "15", "15");
    const std::string name = "an exit '" + id + "'" + (from.empty() ? " for the whole position" : "") + ", "
        + named(calls);
    if (!script.last_error().empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: got the error '" << script.last_error() << "'\n";
        return false;
    }
    // An exit without a comment shows its id there, too.
    const Row expected[]{{"Close position order", "Margin call", 1, 102, call_bar}, {id, id, 2, near_limit, exit_bar}};
    bool ok = true;
    for (int i = 0; i < 2; ++i) {
        const Row& want = expected[i];
        std::string got = "no trade";
        if (i < script.trade_count()) {
            const Trade trade = script.get_trade(i);
            got = words({trade.exit_id, trade.exit_comment, trade.qty, trade.exit_price, trade.exit_bar_index});
        }
        if (got == words(want)) continue;
        std::cerr << "FAIL [" << name << "] trade " << i + 1 << ": expected " << words(want) << ", got " << got << '\n';
        ok = false;
    }
    if (script.trade_count() > 2) {
        std::cerr << "FAIL [" << name << "] expected 2 trades, got " << script.trade_count() << '\n';
        ok = false;
    }
    return ok;
}

// The other way round, with every exit for its own entry: the script's exit takes one unit of three, and money is
// missing on the next bar. The call takes one unit of the same lot, as beside an exit of any other name.
struct Part final : source::PineStrategyHost {
    const std::string id;
    const bool up;

    Part(std::string name, bool is_long) : id(std::move(name)), up(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = up ? 151 : 301;
        config.default_qty_value = 3;
        config.margin_long = 50;
        config.margin_short = 100;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1.0);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("E", up);
        strategy_exit(id, "E", up ? 105 : 95, none, none, none, none, none, {}, 1);
    }
};

bool check_part(bool up) {
    const Bar rising[]{{100, 100, 100, 100, 1, 15 * minute},
                       {100, 101, 100, 101, 1, 30 * minute},
                       {104, 106, 104, 104, 1, 45 * minute},
                       {40, 42, 40, 42, 1, 60 * minute},
                       {42, 42, 42, 42, 1, 75 * minute}};
    const Bar falling[]{{100, 100, 100, 100, 1, 15 * minute},
                        {100, 100, 99, 99, 1, 30 * minute},
                        {96, 96, 94, 96, 1, 45 * minute},
                        {130, 130, 128, 128, 1, 60 * minute},
                        {128, 128, 128, 128, 1, 75 * minute}};
    std::string trades[2];
    bool called = false, ran = true;
    int run = 0;
    for (const char* id : {"x", "Margin call 0"}) {
        Part script(id, up);
        script.run(up ? rising : falling, 5, "15", "15");
        ran = ran && script.last_error().empty();
        for (int i = 0; i < script.trade_count(); ++i) {
            const Trade trade = script.get_trade(i);
            const bool by_account = trade.exit_comment == "Margin call";
            called = called || by_account;
            const std::string who = by_account ? "the account" : "the exit";
            trades[run] += "; " + words({who, who, trade.qty, trade.exit_price, trade.exit_bar_index});
        }
        ++run;
    }
    if (ran && called && trades[0] == trades[1]) return true;
    std::cerr << "FAIL [an exit that has taken one unit of a " << (up ? "long" : "short")
              << " lot] expected a margin call behind it and the same trades under each name, got under 'x'"
              << trades[0] << ", and under 'Margin call 0'" << trades[1] << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* id : {"x", "Margin call 0"})
        for (const char* from : {"S", ""})
            for (const Calls calls : {Calls::again_at_another_price, Calls::on_every_bar, Calls::first_behind_the_call})
                ok &= check(id, from, calls);
    for (const bool up : {false, true}) ok &= check_part(up);
    return ok ? 0 : 1;
}
