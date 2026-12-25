// SPDX-License-Identifier: Apache-2.0
// A script can give its orders new names and comments on every bar. When no order, call, exit or
// lot has them any more, their numbers, rows and letters serve the next ones, so what they take up
// does not grow with the bars. Nothing else changes: no trade and no state hash.
#include "../src/source/order_link_run.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static auto& run(const OrderLink& link) { return *link.run_; }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;
using source::OrderLinkTest;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

std::string of_bar(const char* what, int bar) { return what + (" of bar " + std::to_string(bar)); }

template<class Host>
void play(Host& host, const std::vector<int>& prices) {
    std::vector<Bar> bars;
    for (const double price : prices)
        bars.push_back({price, price + 2, price - 2, price, 1, static_cast<std::int64_t>(bars.size() + 1) * 60000});
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    require(!host.last_run_status() && host.last_error().empty(), "NOT COMPARED: " + host.last_error());
}

// Twenty orders wait below the market. Each bar cancels them and places twenty more, under new
// names or under the same twenty.
struct Waiting final : source::PineStrategyHost {
    static constexpr int at_once = 20;
    const bool anew;
    std::uint64_t rows = 0; // where the pool of the names' rows ends
    int short_of = 0;       // bars that did not begin with twenty orders

    explicit Waiting(bool anew) : anew(anew) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = at_once;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    std::string word(const char* kind, int bar, int k) const {
        return kind + std::to_string(1000000 + (anew ? at_once * bar : 0) + k);
    }
    void on_source_bar(const Bar&) override {
        const auto& run = OrderLinkTest::run(link_);
        const int bar = pine_bar_index();
        if (bar && run.machine.orders().size() != at_once) ++short_of;
        for (int k = 0; k < at_once; ++k) {
            if (bar) strategy_cancel(word("order ", bar - 1, k));
            strategy_entry(word("order ", bar, k), true, 50 + k, absent, 1, word("why ", bar, k));
        }
        rows = std::max(rows, run.note_pool->allocate(0));
    }
    // The next letters begin where the last ones end.
    std::uint64_t bytes() const {
        return rows + OrderLinkTest::run(link_).borrowed.save(std::string_view("?")).offset;
    }
};

void names() {
    constexpr int bars = 5000;
    Waiting in_turn(false), anew(true);
    for (auto* host : {&in_turn, &anew}) {
        play(*host, std::vector<int>(bars, 100));
        require(!host->short_of && !host->trade_count(),
                "NOT COMPARED: " + std::to_string(host->short_of) + " bars without the twenty orders, "
                    + std::to_string(host->trade_count()) + " trades");
    }
    const auto same = in_turn.bytes(), fresh = anew.bytes();
    // What a run has in memory for them anyway goes to no file.
    const auto most = 2 * same + CacheDefaults::LinkWindows{}.note_window_bytes;
    std::cout << "names of 20 orders in " << bars << " bars: " << fresh << " bytes when they are new on every bar, "
              << same << " when they return, " << most << " at most" << std::endl;
    require(fresh <= most, "FAIL: names that nothing has any more stay in the run");
}

// Everything that can hold a name or a comment from one bar to the next: entries that wait and the
// exits that wait for them, lots with their exits, an order with a size of its own and a close by
// name.
struct Busy final : source::PineStrategyHost {
    const bool looks; // for free numbers before each calculation, or never
    std::vector<std::string> standing; // on each bar, in words
    std::size_t orders = 0, covers = 0, exits = 0; // the most at one moment

    Busy(bool looks, std::size_t window) : looks(looks) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.margin_long = config.margin_short = 0;
        config.pyramiding = 100;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_broker_state_hash_recording(true);
        CacheDefaults::LinkWindows windows;
        windows.note_window_bytes = window;
        CacheDefaults{}.apply_link(*this, windows);
    }
    std::size_t notes() const { return OrderLinkTest::run(link_).notes.size(); }
    void on_source_bar(const Bar&) override {
        auto& run = OrderLinkTest::run(link_);
        run.next_look = looks ? 0 : std::numeric_limits<std::size_t>::max();
        orders = std::max(orders, run.machine.orders().size());
        covers = std::max(covers, run.machine.cover().size());
        exits = std::max(exits, run.machine.exit_count());

        const int bar = pine_bar_index();
        const int even = bar - bar % 2, tenth = bar - bar % 10;
        if (bar == even) strategy_entry(of_bar("lot", bar), true, absent, absent, 2, of_bar("opened", bar));
        // Only the last three lots get new exits. An older one keeps the words of its last call.
        for (int from = even; from >= 0 && from > even - 6; from -= 2)
            strategy_exit_with_leg_comments(of_bar("way out", from), of_bar("lot", from), 104 + from % 5, 94,
                                            absent, absent, absent, absent, of_bar("either way", bar), absent,
                                            of_bar("group", from), absent, absent, of_bar("profit", bar),
                                            of_bar("loss", bar), std::nullopt,
                                            // Only an exit in a group has texts for its alerts made.
                                            [&] { return source::ExitAlertTexts{of_bar("alert", bar), {}, {}, {}}; });
        if (bar % 6 == 5) strategy_close(of_bar("lot", even), of_bar("closed", bar), 1);

        if (bar == tenth) {
            if (bar) strategy_cancel(of_bar("waits", bar - 10));
            strategy_entry(of_bar("waits", bar), true, 50, absent, 1, of_bar("asked", bar));
        }
        strategy_exit(of_bar("then out", tenth), of_bar("waits", tenth), 200, 20, absent, absent, absent, absent,
                      of_bar("later", bar));
        if (bar) strategy_cancel(of_bar("sized", bar - 1));
        strategy_order(of_bar("sized", bar), false, 3, 300, absent, {}, 0, of_bar("why", bar));

        std::string told;
        link_.standing_orders([&](const auto& order) {
            told.append(order.id).append(" for ").append(order.from_entry).append(": ").append(order.comment) += '\n';
            return true;
        });
        standing.push_back(std::move(told));
    }
};

struct Report final : ReportC {
    explicit Report(const Busy& host) : ReportC{} { host.fill_report(this); }
    ~Report() { BacktestEngine::free_report(this); }
};

void same() {
    // The first run keeps its letters in the file, the second has room for all of them.
    Busy looking(true, 64), never(false, std::size_t{4} << 20);
    constexpr int wave[] = {100, 103, 106, 103, 100, 97, 93, 97};
    std::vector<int> prices;
    for (int i = 0; i < 400; ++i) prices.push_back(wave[i % 8]);
    for (auto* host : {&looking, &never}) {
        play(*host, prices);
        require(host->orders >= 2 && host->covers && host->exits >= 2 && host->trade_count() > 100,
                "NOT COMPARED: at most " + std::to_string(host->orders) + " orders, " + std::to_string(host->covers)
                    + " calls and " + std::to_string(host->exits) + " exits at one moment, "
                    + std::to_string(host->trade_count()) + " trades");
    }
    std::cout << looking.notes() << " numbers for the names where the run looks for free ones, " << never.notes()
              << " where it never does" << std::endl;
    require(10 * looking.notes() < never.notes(), "FAIL: no number went to another name");

    require(looking.standing.size() == prices.size() && never.standing.size() == prices.size(),
            "NOT COMPARED: the standing orders of each bar expected");
    for (std::size_t i = 0; i < prices.size(); ++i)
        require(looking.standing[i] == never.standing[i],
                "FAIL: other names or comments on bar " + std::to_string(i) + "\n" + looking.standing[i]
                    + "where no number is given twice:\n" + never.standing[i]);

    require(looking.trade_count() == never.trade_count(), "FAIL: another number of trades");
    for (int i = 0; i < never.trade_count(); ++i) {
        const auto a = looking.get_trade(i), b = never.get_trade(i);
        require(a.entry_id == b.entry_id && a.exit_id == b.exit_id && a.entry_comment == b.entry_comment
                    && a.exit_comment == b.exit_comment && a.entry_time == b.entry_time && a.exit_time == b.exit_time
                    && a.entry_price == b.entry_price && a.exit_price == b.exit_price && a.qty == b.qty
                    && a.pnl == b.pnl,
                "FAIL: trade " + std::to_string(i) + " is another one: " + a.entry_id + " (" + a.entry_comment
                    + ") to " + a.exit_id + " (" + a.exit_comment + "), where no number is given twice "
                    + b.entry_id + " (" + b.entry_comment + ") to " + b.exit_id + " (" + b.exit_comment + ")");
    }

    const Report a(looking), b(never);
    const auto count = static_cast<std::int64_t>(prices.size());
    require(a.broker_state_hash && b.broker_state_hash && a.broker_state_hash_len == count
                && b.broker_state_hash_len == count,
            "NOT COMPARED: a state hash for each bar expected");
    for (std::int64_t i = 0; i < count; ++i)
        require(a.broker_state_hash[i] == b.broker_state_hash[i],
                "FAIL: another state after bar " + std::to_string(i) + " than where no number is given twice");
}
} // namespace

int main(int argc, char** argv) try {
    const std::string row = argc == 2 ? argv[1] : "";
    if (row == "names") names();
    else if (row == "same") same();
    else {
        std::cerr << "usage: test_note_renewal names|same\n";
        return 2;
    }
    std::cout << "PASS " << row << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
