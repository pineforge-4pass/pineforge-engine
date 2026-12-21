#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Config = source::PineStrategyConfig;
using Fill = native_order::ExecutionAppliedEvent;
using Bars = std::vector<Bar>;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t quarter_hour = 900'000;

class Check {
public:
    explicit Check(std::string name) : name_(std::move(name)) {}

    template<class T, class U>
    void expect(const std::string& what, const T& got, const U& want) {
        if (got == want) return;
        std::cerr << "FAIL " << name_ << ": " << what << " got " << got
                  << " expected " << want << '\n';
        ok = false;
    }

    template<class T>
    void require(const std::string& what, T got, T want) {
        if (got == want) return;
        std::cerr << "NOT COMPARED " << name_ << ": " << what << " got " << got
                  << " expected " << want << '\n';
        // Stop dependent reads without changing the result of earlier comparisons.
        throw Incomplete{};
    }

    struct Incomplete {};
    bool ok = true;

private:
    std::string name_;
};

template<class Run>
bool scenario(const std::string& name, Run run) {
    Check check(name);
    try {
        run(check);
    } catch (const Check::Incomplete&) {
        // The missing prerequisite was already reported.
    } catch (const std::exception& e) {
        std::cerr << "NOT COMPARED " << name << ": expected completed run, got "
                  << e.what() << '\n';
    }
    // Only a failed comparison counts against the scenario.
    return check.ok;
}

class Book final : public source::PineStrategyHost {
public:
    using Calls = std::function<void(Book&, int)>;
    Book(const Config& config, Calls calls, bool attach = false) : calls_(std::move(calls)) {
        if (attach) attach_pine_execution_adapter();
        configure_pine_strategy(config);
    }

    void market(double tick, double step = 0) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }

    void entry(const std::string& id, bool buy, double qty = missing) {
        strategy_entry(id, buy, missing, missing, qty);
    }

    void on_source_bar(const Bar&) override { calls_(*this, pine_bar_index()); }
    std::string exit_name(int index) const { return closed_trade_exit_id(index); }

    void on_native_applied_event(const Fill& fill, const NativeDecisionContext&) override {
        fills.push_back(fill);
    }

    std::vector<Fill> fills;

private:
    Calls calls_;
};

void completed(Check& check, const Book& book) {
    check.require("run status", book.last_run_status(), 0);
    check.require("run error", book.last_error(), std::string{});
}

int fills_named(const Book& book, const std::string& name) {
    return static_cast<int>(std::count_if(book.fills.begin(), book.fills.end(),
        [&](const Fill& f) { return f.request().label == name; }));
}

const Fill& only_fill(Check& check, const Book& book, const std::string& name) {
    check.require(name + " fills", fills_named(book, name), 1);
    return *std::find_if(book.fills.begin(), book.fills.end(),
        [&](const Fill& f) { return f.request().label == name; });
}

std::string side(bool buy) { return buy ? " long" : " short"; }

// Cancelling the sleeping instruction restores the held lot (docs/order-machine.md:294-301,345-352,358-365).
bool protected_close() {
    enum Action { reopen, direct, alone };
    struct Case { const char* name; Action action; int qty, cap; };
    const Case cases[] = {
        {"reopen then turn", reopen, 1, 1}, {"direct turn", direct, 1, 1},
        {"close alone", alone, 1, 1}, {"two units", reopen, 2, 1},
        {"two slots", reopen, 1, 2},
    };
    Bars bars;
    for (int i = 1; i <= 5; ++i)
        bars.push_back({100, 101, 99, 100, 1000, i * quarter_hour});
    bool ok = true;
    for (auto c : cases) for (bool buy : {true, false}) {
        ok &= scenario(c.name + side(buy), [&](Check& check) {
            Config config;
            config.pyramiding = c.cap;
            config.process_orders_on_close = true;
            double before = missing, after = missing;
            Book book(config, [&](Book& s, int i) {
                if (i == 0) s.entry("held", buy, c.qty);
                if (i == 1) s.strategy_exit("protect", "held", buy ? 120 : 80, buy ? 80 : 120);
                if (i == 2) {
                    before = s.live_position_size();
                    s.strategy_close_all();
                    s.strategy_cancel("protect");
                    if (c.action == reopen) s.entry("reopen", buy, c.qty);
                    if (c.action != alone) s.entry("turn", !buy, c.qty);
                }
                if (i == 3) after = s.live_position_size();
            }, true);
            book.market(1, 1);
            book.run(bars.data(), 5, "15", "15", false);
            completed(check, book);
            check.require("held units", before, (buy ? 1.0 : -1.0) * c.qty);
            if (c.qty != 1 || c.cap != 1) return;
            // The slot is occupied. The turn adds the seed to its own size (docs/order-machine.md:250-257).
            check.expect("reopen fills", fills_named(book, "reopen"), 0);
            if (c.action == alone) {
                check.expect("turn fills", fills_named(book, "turn"), 0);
                check.expect("remaining units", after, 0);
            } else {
                // The earlier close takes the seed first (docs/order-machine.md:310,463-469,539-545,552-565).
                const auto& turn = only_fill(check, book, "turn");
                const int opposite = buy ? -2 : 2;
                check.expect("units closed by turn", turn.closed_units, 0);
                check.expect("units opened by turn", turn.opened_units, opposite);
                check.expect("remaining units", after, opposite);
            }
        });
    }
    return ok;
}

// Rule 3 gives the two extremes separate turns even on a flat bar.
bool market_cascade() {
    const Bar flat{100, 100, 100, 100, 10, 1'800'000};
    const Bar inside{100, 102, 98, 101, 10, 1'800'000};
    const Bar high{102, 102, 98, 100, 10, 1'800'000};
    auto run = [](const char* name, const Bar& first, int limit) {
        return scenario(name + std::to_string(limit), [&](Check& check) {
            const Bar bars[] = {
                {99, 101, 98, 100, 10, 900'000}, first,
                {103, 106, 102, 104, 10, 2'700'000}, {105, 107, 104, 106, 10, 3'600'000},
            };
            Config config;
            config.calc_on_order_fills = true;
            config.pyramiding = limit;
            int placed = 0;
            Book book(config, [&](Book& s, int i) {
                if (placed == 0 ? i != 0 : (!s.current_partial_bar() || placed >= limit)) return;
                s.entry(std::to_string(++placed), true, 1);
            });
            book.run(bars, 4, "15", "15");
            completed(check, book);
            const int first_count = std::min(4, limit);
            const int on_first = static_cast<int>(std::count_if(book.fills.begin(), book.fills.end(),
                [](const Fill& f) { return f.interval_index() == 1; }));
            check.require("first bar fills", on_first, first_count);
            if (limit <= 4) check.require("all fills", static_cast<int>(book.fills.size()), limit);
            for (int i = 0; i < first_count; ++i) {
                const auto& fill = book.fills[i];
                check.expect("bar of fill " + std::to_string(i + 1), fill.interval_index(), 1);
                if (limit == 6) check.expect("flat fill price", fill.resolved_price, 100);
            }
        });
    };
    bool ok = true;
    for (int limit : {1, 3, 5, 6, 8}) ok &= run("flat open, limit ", flat, limit);
    for (int limit : {5, 8}) {
        ok &= run("interior open, limit ", inside, limit);
        ok &= run("high open, limit ", high, limit);
    }
    return ok;
}

Config fixed_units(int cap) {
    Config config;
    config.initial_capital = 100'000;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 1;
    config.pyramiding = cap;
    config.commission_value = 0;
    config.slippage = 0;
    config.process_orders_on_close = false;
    config.calc_on_order_fills = false;
    return config;
}

// Keep the request as written separate from the units traded at the open.
struct Pending {
    int count = -1;
    std::vector<pf_pending_order_v1_t> orders;
    int status = 0;

    void read(Book& book) {
        count = strategy_pending_orders_len(&book);
        for (int i = 0; i < count; ++i) {
            pf_pending_order_v1_t order{};
            status = strategy_pending_order_get(&book, i, &order, sizeof order);
            if (status != 0) return;
            orders.push_back(order);
        }
    }

    void readable(Check& check) const {
        check.require("nonnegative pending count", count >= 0, true);
        check.require("read status at index " + std::to_string(orders.size()), status, 0);
        check.require("readable orders", static_cast<int>(orders.size()), count);
    }

    void short_order(Check& check, const std::string& id, double qty) const {
        const pf_pending_order_v1_t* match = nullptr;
        int hits = 0;
        for (const auto& order : orders) {
            if (order.id != id) continue;
            match = &order;
            ++hits;
        }
        check.require(id + " pending copies", hits, 1);
        check.expect(id + " long flag", int(match->is_long), 0);
        // Rule 18: an omitted size is made at the call, and the view shows it:
        // the market transaction the call froze, cover + open, cut to steps.
        // expectation corrected: NaN -> the frozen transaction units.
        if (std::isnan(qty))
            check.expect(id + " default size", std::isfinite(match->qty)
                         && match->qty == match->pine_frozen_market_instruction_transaction_units, true);
        else check.expect(id + " explicit size", match->qty, qty);
        check.expect(id + " omitted limit", std::isnan(match->limit_price), true);
        check.expect(id + " omitted stop", std::isnan(match->stop_price), true);
    }
};

constexpr std::int64_t start = 1'736'121'600'000LL;
constexpr std::int64_t minute = 60'000;

Config reissue_settings(int cap) {
    Config config = fixed_units(cap);
    config.margin_long = config.margin_short = 100;
    config.commission_type = static_cast<int>(CommissionType::PERCENT);
    return config;
}

void begin_stream(Check& check, Book& book) {
    const Bar warmup[] = {
        {100, 100, 100, 100, 1, start},
        {100, 100, 100, 100, 1, start + minute},
    };
    book.market(1);
    book.fixture_retain_all_events();
    check.require("warmup", book.stream_begin(warmup, 2, "1", "1"), true);
    completed(check, book);
    check.require("units before the open", book.physical_position().signed_units, 1.0);
    check.require("fills before the open", book.fills.size(), std::size_t{1});
    check.expect("seed name", book.fills.front().request().label, "L");
}

void open_minute(Check& check, Book& book, int index) {
    const TradeTick tick{start + index * minute, static_cast<std::uint64_t>(index - 1), 100, 1};
    check.require("opening tick", book.stream_push_tick(tick), true);
    completed(check, book);
    check.expect("pending after open", strategy_pending_orders_len(&book), 0);
}

// The displayed name uses the target, not the written place (docs/order-machine.md:90-100,909).
constexpr char close_all_name[] = "Close position order";
std::string close_name(const std::string& target) { return "Close entry(s) order " + target; }

void portion(Check& check, const Book& book, int index, const std::string& entry,
             double signed_qty, const std::string& exit) {
    const auto row = book.closed_trade(index);
    const auto name = "trade " + std::to_string(index) + " ";
    check.expect(name + "entry", row.entry_id, entry);
    check.expect(name + "long side", row.is_long, signed_qty > 0);
    check.expect(name + "units", row.qty, std::abs(signed_qty));
    check.expect(name + "exit", book.exit_name(index), exit);
}

// A repeat in this calculation corrects the transaction, even at the cap (rule 5).
bool short_reissue() {
    enum Close { none, named, empty, all };
    struct Case { const char* name; int cap; Close close; };
    const Case cases[] = {
        {"no close, one slot", 1, none}, {"named close", 1, named},
        {"close all, one slot", 1, all}, {"no close, three slots", 3, none},
        {"empty target", 3, empty}, {"close all, three slots", 3, all},
    };
    bool ok = true;
    for (auto c : cases) {
        ok &= scenario(c.name, [&](Check& check) {
            Pending first, after_close, last;
            Book book(reissue_settings(c.cap), [&](Book& s, int i) {
                if (i == 0) s.entry("L", true);
                if (i != 1) return;
                s.entry("X", false);
                first.read(s);
                if (c.close == named) s.strategy_close("L");
                if (c.close == empty) s.strategy_close("");
                if (c.close == all) s.strategy_close_all();
                if (c.close != none) after_close.read(s);
                s.entry("X", false, 2);
            }, true);
            begin_stream(check, book);
            first.readable(check);
            first.short_order(check, "X", missing);
            // X projects a short, so no long is left to close (docs/order-machine.md:250-254,294-310).
            if (c.close != none) {
                after_close.readable(check);
                check.require("orders after close", after_close.count, 1);
                after_close.short_order(check, "X", missing);
            }
            last.read(book);
            last.readable(check);
            check.require("orders after reissue", last.count, 1);
            last.short_order(check, "X", 2);
            open_minute(check, book, 2);
            const auto& sale = only_fill(check, book, "X");
            const auto lots = book.native_open_lots(missing);
            check.require("open lots", lots.size(), std::size_t{1});
            check.expect("short name", lots[0].entry_label, "X");
            check.expect("short price", lots[0].entry_price, 100);
            // One sale takes L and opens the rest as X (docs/order-machine.md:265-278,463-469,578-582).
            check.require("seed and reversal fills", static_cast<int>(book.fills.size()), 2);
            check.expect("signed transaction", sale.opened_units - sale.closed_units, -2);
            check.expect("closed by reversal", sale.closed_units, 1);
            check.expect("opened by reversal", sale.opened_units, -1);
            check.expect("short units", lots[0].signed_units, -1);
            check.expect("position", book.physical_position().signed_units, -1);
            check.require("closed trades", book.closed_trade_count(), std::size_t{1});
            portion(check, book, 0, "L", 1, "X");
            const auto seed = book.closed_trade(0);
            check.expect("entry price", seed.entry_price, 100);
            check.expect("exit price", seed.exit_price, 100);
            check.expect("entry time", seed.entry_time, start + minute);
            check.expect("exit time", seed.exit_time, start + 2 * minute);
        });
    }
    return ok;
}

bool two_default_names() {
    return scenario("two default shorts", [](Check& check) {
        Book book(reissue_settings(3), [](Book& s, int i) {
            if (i == 0) s.entry("L", true);
            if (i == 1) {
                s.entry("X", false);
                s.strategy_close_all();
                s.entry("Y", false);
            }
        }, true);
        begin_stream(check, book);
        Pending pending;
        pending.read(book);
        pending.readable(check);
        pending.short_order(check, "X", missing);
        pending.short_order(check, "Y", missing);
        open_minute(check, book, 2);
        const auto lots = book.native_open_lots(missing);
        check.require("short lots", lots.size(), std::size_t{2});
        check.expect("position", book.physical_position().signed_units, -2);
        for (int i = 0; i < 2; ++i) {
            const std::string name = i == 0 ? "X" : "Y";
            check.expect(name + " fills", fills_named(book, name), 1);
            check.expect("entry name", lots[i].entry_label, name);
            check.expect(name + " units", lots[i].signed_units, -1);
        }
    });
}

bool close_then_reissue() {
    enum Next { repeat, amend, another };
    bool ok = true;
    for (Next next : {repeat, amend, another}) {
        const bool comments = next != repeat;
        const bool two = next == another;
        const char* name = two ? "distinct shorts" : comments ? "amended short" : "repeated short";
        ok &= scenario(name, [&](Check& check) {
            Pending first, last;
            Book book(reissue_settings(3), [&](Book& s, int i) {
                if (i == 0) s.entry("L", true);
                if (i == 1) {
                    s.strategy_close_all();
                    s.strategy_entry("X", false, missing, missing, missing,
                                     comments ? "queued definition" : "");
                    first.read(s);
                    s.strategy_entry(two ? "Y" : "X", false, missing, missing, 2,
                                     comments ? "reissued definition" : "");
                }
                if (i == 2 && comments) s.entry("Z", false, 1);
            }, true);
            begin_stream(check, book);
            first.readable(check);
            check.require("close and first short", first.count, 2);
            first.short_order(check, "X", missing);
            last.read(book);
            last.readable(check);
            check.require("orders before open", last.count, two ? 3 : 2);
            last.short_order(check, "X", two ? missing : 2);
            if (two) last.short_order(check, "Y", 2);

            open_minute(check, book, 2);
            const auto lots = book.native_open_lots(missing);
            check.require("surviving lots", static_cast<int>(lots.size()), two ? 2 : 1);
            check.require("seed, close and short fills", static_cast<int>(book.fills.size()), two ? 4 : 3);
            const auto& close = book.fills[1];
            check.expect("units closed", close.closed_units, 1);
            check.expect("units opened by close", close.opened_units, 0);
            check.expect("position", book.physical_position().signed_units, two ? -3 : -2);
            for (std::size_t i = 0; i < lots.size(); ++i) {
                const std::string id = i == 0 ? "X" : "Y";
                const bool original = two && i == 0;
                const auto& fill = only_fill(check, book, id);
                check.expect(id + " follows close", fill.ordinal > close.ordinal, true);
                check.expect(id + " lot", lots[i].entry_label, id);
                check.expect(id + " units", lots[i].signed_units, original ? -1 : -2);
                if (comments)
                    check.expect(id + " comment", lots[i].entry_comment,
                                 original ? "queued definition" : "reissued definition");
            }
            if (!comments) return;
            check.require("next close", book.stream_advance_time(start + 3 * minute), true);
            Pending following;
            following.read(book);
            following.readable(check);
            check.require("orders after next close", following.count, 1);
            following.short_order(check, "Z", 1);
            open_minute(check, book, 3);
            check.expect("next short", only_fill(check, book, "Z").opened_units, -1);
        });
    }
    return ok;
}

bool market_then_limit() {
    return scenario("market then limit under one name", [](Check& check) {
        auto config = reissue_settings(1);
        config.initial_capital = 1'000'000;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.25;
        const Bar bars[] = {
            {100.25, 100.25, 100.25, 100.25, 1, start},
            {101.5, 103, 101.5, 102.25, 1, start + minute},
            {102.25, 102.25, 102, 102, 1, start + 2 * minute},
        };
        Pending market;
        std::vector<NativeOpenLot> held, released;
        int after_retry = -1, after_close = -1, remaining = -1;
        int closed = -1;
        Book book(config, [&](Book& s, int i) {
            if (i == 0) s.entry("L", true);
            if (i == 1) {
                s.entry("S", false);
                market.read(s);
                s.strategy_entry("S", false, 101.75, missing, missing, {}, "g1", 2);
                after_retry = s.pending_order_count();
                s.strategy_close_all();
                after_close = s.pending_order_count();
                held = s.native_open_lots(missing);
            }
            if (i == 2) {
                remaining = strategy_pending_orders_len(&s);
                released = s.native_open_lots(missing);
                closed = static_cast<int>(s.closed_trade_count());
            }
        }, true);
        book.market(0.25);
        book.fixture_retain_all_events();
        book.run(bars, 3, "", "", true, 4, MagnifierDistribution::ENDPOINTS);
        completed(check, book);
        market.readable(check);
        market.short_order(check, "S", missing);
        check.require("lots before open", held.size(), std::size_t{1});
        check.expect("original long", held[0].entry_label, "L");
        check.expect("original units", held[0].signed_units, 1);
        // The capped retry removes S but leaves its play (docs/order-machine.md:250-257,275,294-310).
        check.expect("orders after priced retry", after_retry, 0);
        check.expect("orders after close all", after_close, 0);
        // Nothing trades at the next open (docs/order-machine.md:463-469,552-565,847-850).
        check.require("only the seed filled", book.fills.size(), std::size_t{1});
        check.expect("only fill", book.fills.front().request().label, "L");
        check.expect("closed lots before the final mark", closed, 0);
        check.require("remaining lots", released.size(), std::size_t{1});
        check.expect("surviving long", released[0].entry_label, "L");
        check.expect("surviving units", released[0].signed_units, 1);
        check.expect("pending at next calculation", remaining, 0);
    });
}

bool delayed_close() {
    constexpr std::int64_t first = 1'736'683'200'000LL;
    Bars bars;
    for (int i = 0; i < 30; ++i) {
        const double p = 100 + i / 6;
        bars.push_back({p, p, p, p, 1, first + i * 10 * minute});
    }
    bool ok = true;
    enum Action { plain, repeated, distinct };
    struct Case { const char* name; Action action; };
    const Case cases[] = {
        {"plain buy before close", plain}, {"repeated named close", repeated},
        {"two written closes", distinct},
    };
    for (auto c : cases) {
        ok &= scenario(c.name, [&](Check& check) {
            const bool flip = c.action == plain;
            const bool two = c.action == distinct;
            int pending = -1;
            Pending waiting;
            Book book({}, [&](Book& s, int i) {
                if (i == 0) s.entry("seed", false);
                if (i == 2) {
                    if (flip) {
                        s.strategy_order("flip", true, 2);
                        s.strategy_close("seed");
                    } else if (two) {
                        s.strategy_close("seed", "first", 1, missing, false, 1);
                        s.entry("withdraw", true);
                        s.strategy_close("seed", "second", 1, missing, false, 2);
                        s.entry("keep", true);
                    } else {
                        s.strategy_close("seed", "", 1, missing, false, 17);
                        s.entry("next", true);
                        s.strategy_close("seed", "resized", 1, missing, false, 17);
                    }
                    if (!flip) waiting.read(s);
                }
                if (i == 3) pending = s.pending_order_count();
            });
            book.market(1);
            book.fixture_retain_all_events();
            book.run(bars.data(), static_cast<int>(bars.size()), "10", "60", true);
            completed(check, book);
            const auto& seed = only_fill(check, book, "seed");
            check.require("seed sale", seed.opened_units, -1.0);
            check.require("seed price", seed.resolved_price, 101.0);
            check.require("closed seeds", book.closed_trade_count(), std::size_t{1});
            const auto row = book.closed_trade(0);
            check.expect("seed closed", row.qty, 1);
            check.expect("closing bar", row.exit_bar_index, 3);
            check.expect("closing price", row.exit_price, 103);
            if (flip) {
                const auto& turn = only_fill(check, book, "flip");
                check.expect("fill bar", turn.interval_index(), 3);
                check.expect("fill price", turn.resolved_price, 103);
                check.expect("closed", turn.closed_units, 1);
                check.expect("opened", turn.opened_units, 1);
                check.expect("only seed and flip", static_cast<int>(book.fills.size()), 2);
                check.expect("new position", book.physical_position().signed_units, 1);
            } else {
                // No projected short remains for the second close (docs/order-machine.md:250-257,294-310).
                const std::string entry = two ? "withdraw" : "next";
                waiting.readable(check);
                check.require("first close and buy pending", waiting.count, 2);
                const auto queued = std::count_if(waiting.orders.begin(), waiting.orders.end(),
                    [&](const auto& order) { return order.id == entry && order.is_long; });
                check.expect("waiting buy " + entry, queued, 1);
                // The two buys settle in queue order (docs/order-machine.md:246,463-469,482,539-545,552).
                check.require("seed, close and buy", book.fills.size(), std::size_t{3});
                const auto& close = book.fills[1];
                if (two) check.expect("first close comment", close.request().comment, "first");
                else check.expect("repeat did not replace close", close.request().comment != "resized", true);
                check.expect("close units", close.closed_units, 1);
                check.expect("opened by close", close.opened_units, 0);
                check.expect("displayed closer", book.exit_name(0), close_name("seed"));
                const auto& buy = only_fill(check, book, entry);
                check.expect("buy follows close", buy.ordinal > close.ordinal, true);
                check.expect("buy bar", buy.interval_index(), 3);
                check.expect("buy price", buy.resolved_price, 103);
                check.expect("buy closed", buy.closed_units, 0);
                check.expect("buy opened", buy.opened_units, 1);
                if (two) check.expect("second buy fills", fills_named(book, "keep"), 0);
                check.expect("new position", book.physical_position().signed_units, 1);
                check.expect("pending at next close", pending, 0);
                check.expect("pending at finish", book.pending_order_count(), 0);
            }
        });
    }
    return ok;
}

Bars rising_bars(bool magnified) {
    constexpr std::int64_t first = 1'794'787'200'000LL;
    const int parts = magnified ? 3 : 1;
    Bars bars;
    for (int i = 0; i < 6 * parts; ++i) {
        const double p = 100 + i / parts;
        bars.push_back({p, p + 0.5, p - 0.5, p, 100, first + i * (quarter_hour / parts)});
    }
    return bars;
}

void unit_trade(Check& check, const Book& book, int index, const std::string& id,
                bool buy, int from, int to, const std::string& closer = close_all_name) {
    portion(check, book, index, id, buy ? 1 : -1, closer);
    const auto row = book.closed_trade(index);
    check.expect(id + " entry bar", row.entry_bar_index, from);
    check.expect(id + " exit bar", row.exit_bar_index, to);
}

enum class Plan { same, two_seeds, opposite, before_all, after_all, cancel_first };

struct CloseCase {
    const char* name;
    Plan plan;
    int cap;
    bool explicit_size = false;
};

void after_close(Check& check, CloseCase c, bool buy, bool magnified) {
    const bool two = c.plan == Plan::two_seeds;
    const bool before_all = c.plan == Plan::before_all;
    const bool after_all = c.plan == Plan::after_all;
    const bool cancel = c.plan == Plan::cancel_first;
    const bool other_side = c.plan == Plan::opposite || before_all || after_all;
    const bool replacement = other_side ? !buy : buy;
    const double size = c.explicit_size ? 1 : missing;
    double before = missing, after = missing;
    Book book(fixed_units(c.cap), [&](Book& s, int i) {
        if (i == 0) s.entry(two ? "base1" : "base", buy, size);
        if (i == 1 && two) s.entry("base2", buy, size);
        if (i == 2) {
            before = s.live_position_size();
            if (before_all) {
                s.entry("a", !buy, size);
                s.entry("b", !buy, size);
                s.strategy_close_all();
            } else {
                if (two) {
                    s.strategy_close("base1", {}, missing, missing, false, 1);
                    s.strategy_close("base2", {}, missing, missing, false, 2);
                } else if (after_all) {
                    s.strategy_close_all();
                } else {
                    s.strategy_close("base");
                }
                s.entry("a1", replacement, size);
                if (cancel) s.strategy_cancel("a1");
                s.entry("a2", replacement, size);
                if (c.cap == 2) s.entry("a3", replacement, size);
            }
        }
        if (i == 3) {
            after = s.live_position_size();
            s.strategy_close_all();
        }
    });
    book.market(0.01, 0.001);
    const auto bars = rising_bars(magnified);
    book.run(bars.data(), static_cast<int>(bars.size()), magnified ? "5" : "15", "15", magnified);
    completed(check, book);
    const int seeds = two ? 2 : 1;
    check.require("seed units", before, (buy ? 1.0 : -1.0) * seeds);
    check.expect("final position", book.live_position_size(), 0);
    // Cancelling a1 restores the occupied slot (docs/order-machine.md:250-257,294-301,345-352).
    const int admitted = cancel ? 0 : c.cap;
    check.expect("replacement units", after, replacement ? admitted : -admitted);
    check.require("trades", static_cast<int>(book.closed_trade_count()), seeds + admitted);
    // A reversal names itself; closes display their targets (docs/order-machine.md:90-100,578-582).
    const std::string seed = two ? "base1" : "base";
    const std::string closer = before_all ? "a" : after_all ? close_all_name : close_name(seed);
    unit_trade(check, book, 0, seed, buy, 1, 3, closer);
    if (two) unit_trade(check, book, 1, "base2", buy, 2, 3, close_name("base2"));
    if (cancel) {
        check.expect("second entry fills", fills_named(book, "a2"), 0);
        return;
    }
    unit_trade(check, book, seeds, before_all ? "a" : "a1", replacement, 3, 4);
    if (admitted == 2) unit_trade(check, book, seeds + 1, "a2", replacement, 3, 4);
}

bool close_slots() {
    const CloseCase both_feeds[] = {
        {"one slot", Plan::same, 1}, {"two slots", Plan::same, 2},
        {"explicit units", Plan::same, 2, true}, {"two seeds", Plan::two_seeds, 2},
        {"opposite entries", Plan::opposite, 1},
    };
    const CloseCase chart_only[] = {
        {"cancel first", Plan::cancel_first, 1}, {"entries before close all", Plan::before_all, 1},
        {"entries after close all", Plan::after_all, 1},
    };
    bool ok = true;
    for (bool buy : {true, false}) {
        auto run = [&](CloseCase c, bool magnified) {
            const auto label = c.name + side(buy) + (magnified ? " magnified" : " chart");
            ok &= scenario(label, [&](Check& check) { after_close(check, c, buy, magnified); });
        };
        for (auto c : both_feeds) {
            run(c, false);
            run(c, true);
        }
        for (auto c : chart_only) run(c, false);
    }
    return ok;
}

bool reversal_slots() {
    enum Close { base, two_seeds, turn, repeat };
    struct Case { const char* name; Close close; };
    const Case cases[] = {
        {"turn with third entry", base}, {"turn with two seeds", two_seeds},
        {"close the new name", turn}, {"repeat the turn", repeat},
    };
    const auto bars = rising_bars(true);
    bool ok = true;
    for (auto c : cases) for (bool buy : {true, false}) {
        ok &= scenario(c.name + side(buy), [&](Check& check) {
            const bool two = c.close == two_seeds;
            const bool again = c.close == repeat;
            double before = missing, after = missing;
            int pending = -1;
            Book book(fixed_units(2), [&](Book& s, int i) {
                if (i == 0) s.entry(two ? "base1" : "base", buy);
                if (two && i == 1) s.entry("base2", buy);
                if (i == 2) {
                    before = s.live_position_size();
                    s.entry("turn", !buy);
                    s.strategy_close(two ? "base1" : c.close == turn ? "turn" : "base");
                    s.entry(again ? "turn" : "other", !buy);
                    if (c.close == base) s.entry("third", !buy);
                }
                if (i == 3) {
                    after = s.live_position_size();
                    pending = s.pending_order_count();
                    s.strategy_close_all();
                }
            });
            book.market(0.01, 0.001);
            book.run(bars.data(), static_cast<int>(bars.size()), "5", "15", true);
            completed(check, book);
            const int seeds = two ? 2 : 1;
            check.require("seed units", before, (buy ? 1.0 : -1.0) * seeds);
            check.expect("pending after turn", pending, 0);
            check.expect("units after turn", after, again ? 0 : buy ? -2 : 2);
            check.expect("final position", book.live_position_size(), 0);
            check.require("trades", static_cast<int>(book.closed_trade_count()), seeds + (again ? 0 : 2));
            // Only cleanup displays the full close name (docs/order-machine.md:96-100,539-545,578-582).
            unit_trade(check, book, 0, two ? "base1" : "base", buy, 1, 3, "turn");
            if (two) unit_trade(check, book, 1, "base2", buy, 2, 3, "turn");
            if (!again) {
                unit_trade(check, book, seeds, "turn", !buy, 3, 4);
                unit_trade(check, book, seeds + 1, "other", !buy, 3, 4);
            }
        });
    }
    return ok;
}

// Size in call order, settle buys first, and report each cut in sequence
// (docs/order-machine.md:250-263,294-301,463-470,539-545,552-565,841-845).
struct Portion {
    std::string entry;
    int units;
    std::string exit;
};

struct Holding {
    int lots;
    int units;
};

struct Cycle {
    Cycle(const std::string& tag, int seed, int cap = 3)
        : prefix(tag + "-"), before(seed), config(fixed_units(cap)) {
        config.process_orders_on_close = true;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    }

    std::string prefix;
    double before;
    Config config;
    double step = 0;
    bool magnified = false;
    bool level_bars = false;
    int decision = 2;

    void pair(Book& s, bool buy, bool turn_first, double qty = 1) const {
        if (turn_first) s.entry(prefix + "turn", !buy, qty);
        s.entry(prefix + "reopen", buy, qty);
        if (!turn_first) s.entry(prefix + "turn", !buy, qty);
    }

    // A named close displays the target even when FIFO reports another lot
    // (docs/order-machine.md:96-100,539-545).
    Portion close(const std::string& entry, int units, const std::string& target) const {
        return {prefix + entry, units, close_name(prefix + target)};
    }

    Portion cut(const std::string& entry, int units, const std::string& exit) const {
        return {prefix + entry, units, prefix + exit};
    }

    Portion cleanup(const std::string& entry, int units) const {
        return {prefix + entry, units, close_all_name};
    }

    bool run(Holding survivors, Book::Calls calls, const std::vector<Portion>& portions) const {
        return scenario("paired orders " + prefix.substr(0, prefix.size() - 1), [&](Check& check) {
            Bars bars;
            constexpr std::int64_t first = 1'704'067'200'000LL;
            for (int i = 0; i < 6; ++i) {
                const double p = level_bars ? 200 : 200 + i;
                bars.push_back({p, p + 0.5, p - 0.5, p, 1000, first + i * quarter_hour});
            }
            int held = -1, final_lots = -1;
            double initial = missing, held_units = missing, final_units = missing;
            Book book(config, [&](Book& s, int i) {
                if (i == decision) initial = s.live_position_size();
                if (i <= decision) calls(s, i);
                if (i == decision + 1) {
                    held = static_cast<int>(s.physical_position().lot_count);
                    held_units = s.live_position_size();
                    s.strategy_close_all();
                }
                if (i == decision + 2) {
                    s.strategy_cancel_all();
                    final_lots = static_cast<int>(s.physical_position().lot_count);
                    final_units = s.live_position_size();
                }
            });
            book.market(0.01, step);
            book.set_syminfo_pointvalue(1);
            if (magnified)
                book.run(bars.data(), 6, "15", "15", true, 4, MagnifierDistribution::ENDPOINTS);
            else
                book.run(bars.data(), 6, "15", "15", false);
            completed(check, book);
            check.require("units before pair", initial, before);
            check.expect("surviving lots", held, survivors.lots);
            check.expect("surviving units", held_units, survivors.units);
            check.expect("lots after cleanup", final_lots, 0);
            check.expect("units after cleanup", final_units, 0);
            check.require("closed trades", book.closed_trade_count(), portions.size());
            for (std::size_t i = 0; i < portions.size(); ++i) {
                const auto& item = portions[i];
                portion(check, book, static_cast<int>(i), item.entry, item.units, item.exit);
            }
        });
    }
};

bool alternating_sides() {
    enum Calls { close_reopen, close_turn, add };
    struct Case { const char* tag; int seed, cap; Calls calls; bool percent = false; };
    const Case cases[] = {
        {"t7", 1, 3, close_reopen, true}, {"t8", -1, 3, close_reopen, true},
        {"f1", 1, 3, close_reopen}, {"f2", 1, 3, close_turn},
        {"f3", -1, 3, close_reopen}, {"f4", -1, 3, close_turn},
        {"fk1", 1, 3, add}, {"fk2", -1, 3, add},
        {"h1", 1, 1, close_reopen}, {"h2", 1, 1, close_turn},
        {"h3", -1, 1, close_reopen}, {"h4", -1, 1, close_turn},
        {"hk1", 1, 1, add}, {"hk2", -1, 1, add},
    };
    bool ok = true;
    for (auto c : cases) {
        Cycle cycle(c.tag, c.seed, c.cap);
        if (c.percent) cycle.config.commission_type = static_cast<int>(CommissionType::PERCENT);
        const bool buy = c.seed > 0;
        // Only a full slot without a preceding close blocks the addition. The buy
        // settles first, then the sell cuts it (docs/order-machine.md:250-257,310,463-469,539-545).
        std::vector<Portion> parts;
        if (c.calls == add) parts.push_back(cycle.cut("base", c.seed, "turn"));
        else parts.push_back(cycle.close("base", c.seed, "base"));
        if (c.calls != add || c.cap > 1) {
            if (buy) parts.push_back(cycle.cut("reopen", 1, "turn"));
            else parts.push_back(cycle.cut("turn", 1, "reopen"));
        }
        if (c.calls == close_turn) parts.push_back(cycle.cleanup("reopen", c.seed));
        else parts.push_back(cycle.cleanup("turn", -c.seed));
        ok &= cycle.run({1, c.calls == close_turn ? c.seed : -c.seed}, [&](Book& s, int i) {
            if (i == 0) s.entry(cycle.prefix + "base", buy, 1);
            if (i == 2) {
                if (c.calls != add) s.strategy_close(cycle.prefix + "base");
                cycle.pair(s, buy, c.calls == close_turn);
            }
        }, parts);
    }
    return ok;
}

bool opposing_prices() {
    // Both limits qualify at 202, but the two stops are on separate legs
    // (docs/order-machine.md:144-160,299,463-470,486-491).
    Cycle limits("bl", 0);
    bool ok = limits.run({0, 0}, [&](Book& s, int i) {
        if (i != 2) return;
        s.strategy_entry("bl-short", false, 200, missing, 1);
        s.strategy_entry("bl-long", true, 205, missing, 1);
    }, {limits.cut("long", 1, "short")});
    Cycle stops("bs", 0);
    stops.level_bars = true;
    ok &= stops.run({0, 0}, [&](Book& s, int i) {
        if (i != 2) return;
        s.strategy_entry("bs-short", false, missing, 199.75, 1);
        s.strategy_entry("bs-long", true, missing, 200.25, 1);
    }, {stops.cut("short", -1, "long")});
    return ok;
}

bool sell_then_buy() {
    enum Change { fixed, ticket_fee, percent_fee, explicit_one };
    struct Case {
        const char* tag;
        int seed, cap, qty;
        Change change = fixed;
        int long_margin = 100, short_margin = 100;
    };
    const Case cases[] = {
        {"d2", 0, 1, 1, ticket_fee}, {"c2", 0, 3, 2},
        {"a2", 0, 3, 1}, {"b2", 0, 1, 1},
        {"e1", 6, 1, 2}, {"g1", 6, 1, 1},
        {"bk", 0, 1, 1, fixed, 25, 25}, {"bqt", 0, 1, 1, explicit_one},
        {"bkl", 0, 1, 1, fixed, 25, 100}, {"bks", 0, 1, 1, fixed, 100, 25},
        {"cp1", 0, 1, 1, percent_fee}, {"q5f", 0, 3, 5},
    };
    bool ok = true;
    for (auto c : cases) {
        Cycle cycle(c.tag, c.seed, c.cap);
        auto& config = cycle.config;
        config.default_qty_value = c.qty;
        config.margin_long = c.long_margin;
        config.margin_short = c.short_margin;
        if (c.change == ticket_fee) config.commission_value = 0.25;
        if (c.change == percent_fee) {
            config.commission_type = static_cast<int>(CommissionType::PERCENT);
            config.commission_value = 0.1;
        }
        const bool explicit_qty = c.change == explicit_one;
        if (explicit_qty) config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        std::vector<Portion> parts;
        // Explicit units override the default. L buys twice the request, S leaves half
        // (docs/order-machine.md:250-254,294-299,463-469,539-545,625-634).
        if (c.seed) parts.push_back(cycle.cut("base", c.seed, "S"));
        parts.push_back(cycle.cut("L", c.qty, "S"));
        parts.push_back(cycle.cleanup("L", c.qty));
        ok &= cycle.run({1, c.qty}, [&](Book& s, int i) {
            if (i == 0 && c.seed) s.entry(cycle.prefix + "base", true, c.seed);
            if (i == 2) {
                s.entry(cycle.prefix + "S", false, explicit_qty ? 1 : missing);
                s.entry(cycle.prefix + "L", true, explicit_qty ? 1 : missing);
            }
        }, parts);
    }
    return ok;
}

bool turn_then_reopen() {
    // The buy opens two. The sell takes each seed and one reopened unit
    // (docs/order-machine.md:250-254,294-299,463-469,539-545,552-565).
    Cycle large("bj3", 3, 1);
    bool ok = large.run({1, 1}, [&](Book& s, int i) {
        if (i == 0) s.entry("bj3-base", true, 3);
        if (i == 2) large.pair(s, true, true, missing);
    }, {large.cut("base", 3, "turn"), large.cut("reopen", 1, "turn"), large.cleanup("reopen", 1)});
    Cycle two("bj2", 2);
    ok &= two.run({1, 1}, [&](Book& s, int i) {
        if (i == 0) s.entry("bj2-base", true, 1);
        if (i == 1) s.entry("bj2-base2", true, 1);
        if (i == 2) two.pair(s, true, true, missing);
    }, {two.cut("base", 1, "turn"), two.cut("base2", 1, "turn"),
        two.cut("reopen", 1, "turn"), two.cleanup("reopen", 1)});
    Cycle one("btf", 1, 1);
    ok &= one.run({1, 1}, [&](Book& s, int i) {
        if (i == 0) s.entry("btf-base", true, 1);
        if (i == 2) one.pair(s, true, true);
    }, {one.cut("base", 1, "turn"), one.cut("reopen", 1, "turn"), one.cleanup("reopen", 1)});
    return ok;
}

bool pair_with_companion() {
    enum Extra {
        next_open, smaller_bars, two_slots, slip, bracket, cancel_group, plain_limit,
        plain_seed, take_one, second_reopen, second_turn, limit_exit, stop_exit, trail,
        group_name, group_kind, entry_limit, entry_stop
    };
    struct Case { const char* tag; Extra extra; };
    const Case cases[] = {
        {"ba", next_open}, {"bb", smaller_bars}, {"bc", two_slots}, {"be", slip},
        {"bg", bracket}, {"bh", cancel_group}, {"bi", plain_limit}, {"bob", plain_seed},
        {"bpeb", take_one}, {"btss", second_reopen}, {"btsl", second_turn},
        {"bgl", limit_exit}, {"bgs", stop_exit}, {"bgt", trail},
        {"bhn", group_name}, {"bht", group_kind}, {"bil", entry_limit}, {"bis", entry_stop},
    };
    bool ok = true;
    for (auto c : cases) {
        const auto extra = c.extra;
        Cycle cycle(c.tag, -1, extra == two_slots ? 2 : 3);
        cycle.config.process_orders_on_close = extra != next_open;
        cycle.magnified = extra == smaller_bars;
        if (extra == slip) cycle.config.slippage = 1;
        const auto& p = cycle.prefix;
        const auto base = p + "base";
        const auto exit = p + "exit";
        std::vector<Portion> parts;
        // Resting companions cannot reorder markets. Each sell cuts the oldest long
        // (docs/order-machine.md:294-299,463-469,512-519,539-545,552-565).
        if (extra == take_one) parts.push_back(cycle.cut("base", -1, "px"));
        parts.push_back(cycle.cut("base", -1, "turn"));
        parts.push_back(cycle.cut("turn", 1, "reopen"));
        if (extra == second_reopen) parts.push_back(cycle.cut("turn", 1, "reopen2"));
        parts.push_back(cycle.cleanup("turn", 1));
        if (extra == second_turn) parts.push_back(cycle.cleanup("turn2", 1));
        const int longs = extra == second_turn ? 2 : 1;
        ok &= cycle.run({longs, longs}, [&](Book& s, int i) {
            if (i == 0) {
                if (extra == plain_seed) s.strategy_order(base, false, 1);
                else s.entry(base, false, extra == take_one ? 2 : 1);
            }
            if (i == 1) {
                if (extra == take_one)
                    s.strategy_exit(p + "px", base, 205, missing, missing, missing, missing, 100, {}, 1);
                if (extra == bracket) s.strategy_exit(exit, base, 50, 500);
                if (extra == limit_exit) s.strategy_exit(exit, base, 50, missing);
                if (extra == stop_exit) s.strategy_exit(exit, base, missing, 500);
                if (extra == trail) s.strategy_exit(exit, base, missing, missing, missing, 50, 50);
                if (extra == cancel_group || extra == group_kind || extra == group_name)
                    s.strategy_entry(p + "oca", true, 50, missing, 1, {},
                                     extra == group_kind ? "" : p + "grp", extra == group_name ? 0 : 1);
            }
            if (i == 2) {
                s.entry(p + "reopen", false, 1);
                if (extra == second_reopen) s.entry(p + "reopen2", false, 1);
                s.entry(p + "turn", true, 1);
                if (extra == second_turn) s.entry(p + "turn2", true, 1);
                if (extra == plain_limit) s.strategy_order(p + "ord", true, 1, 50, missing);
                if (extra == entry_limit) s.strategy_entry(p + "lim", true, 50, missing, 1);
                if (extra == entry_stop) s.strategy_entry(p + "stp", true, missing, 500, 1);
            }
        }, parts);
    }
    return ok;
}

bool pair_after_close() {
    bool ok = true;
    for (bool explicit_size : {false, true}) {
        Cycle relative(explicit_size ? "bpxu" : "bpx", -1);
        const auto& p = relative.prefix;
        // One unit reaches the relative target at the next open
        // (docs/order-machine.md:358-365,390-414,443,463-473,486-491,552-562).
        ok &= relative.run({0, 0}, [&](Book& s, int i) {
            if (i == 0) s.entry(p + "base", false, 1);
            if (i == 2) {
                s.strategy_close(p + "base");
                relative.pair(s, false, false);
                s.strategy_exit(p + "px", p + "turn", missing, missing, missing, missing,
                                missing, 100, {}, explicit_size ? 1 : missing, {}, 100, 100);
            }
        }, {relative.close("base", -1, "base"), relative.cut("turn", 1, "reopen"),
            relative.cut("turn", 1, "px")});
    }
    for (bool grid : {false, true}) for (bool partial : {false, true}) {
        const char* tag = partial ? (grid ? "bpcq" : "bpc") : (grid ? "bcaq" : "bca");
        Cycle cycle(tag, partial ? -6 : -1);
        if (grid) cycle.step = 1;
        const auto base = cycle.prefix + "base";
        // After a cut of two, the buy takes four more and opens two. The sell cuts one
        // (docs/order-machine.md:250-254,294-310,463-469,539-545,552-565).
        std::vector<Portion> parts;
        if (partial) {
            parts.push_back(cycle.close("base", -2, "base"));
            parts.push_back(cycle.cut("base", -4, "turn"));
        } else {
            parts.push_back(cycle.cleanup("base", -1));
        }
        parts.push_back(cycle.cut("turn", 1, "reopen"));
        parts.push_back(cycle.cleanup("turn", 1));
        ok &= cycle.run({1, 1}, [&](Book& s, int i) {
            if (i == 0) s.entry(base, false, partial ? 6 : 1);
            if (i == 2) {
                if (partial) s.strategy_close(base, {}, 2);
                else s.strategy_close_all();
                cycle.pair(s, false, false);
            }
        }, parts);
    }
    Cycle named("boic", -1);
    named.decision = 3;
    // FIFO reports the oldest lot with the close's target name
    // (docs/order-machine.md:96-100,305-310,463-469,539-545,841-845).
    ok &= named.run({1, 1}, [&](Book& s, int i) {
        if (i == 0) s.entry("boic-other", false, 1);
        if (i == 1) s.entry("boic-base", false, 1);
        if (i == 2) s.strategy_close("boic-base");
        if (i == 3) {
            s.strategy_close("boic-other");
            named.pair(s, false, false);
        }
    }, {named.close("other", -1, "base"), named.close("base", -1, "other"),
        named.cut("turn", 1, "reopen"), named.cleanup("turn", 1)});
    return ok;
}

} // namespace

int main() {
    bool ok = protected_close();
    ok &= market_cascade();
    ok &= short_reissue();
    ok &= two_default_names();
    ok &= close_then_reissue();
    ok &= market_then_limit();
    ok &= delayed_close();
    ok &= close_slots();
    ok &= reversal_slots();
    ok &= alternating_sides();
    ok &= opposing_prices();
    ok &= sell_then_buy();
    ok &= turn_then_reopen();
    ok &= pair_with_companion();
    ok &= pair_after_close();
    return ok ? 0 : 1;
}
