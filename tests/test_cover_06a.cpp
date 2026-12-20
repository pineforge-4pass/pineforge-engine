#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1736121600000LL;

struct Checks {
    const std::string name;
    bool ok = true;

    template<class A, class B>
    void equal(const char* field, const A& actual, const B& expected) {
        if (actual == expected) return;
        std::cerr << std::setprecision(17) << name << " FAIL " << field << ": " << actual
                  << " expected " << expected << '\n';
        ok = false;
    }

    void near(const char* field, double actual, double expected) {
        if (std::abs(actual - expected) <= 1e-9) return;
        equal(field, actual, expected);
    }

    bool ready(const source::PineStrategyHost& host, int closed) {
        if (host.last_error().empty() && host.trade_count() == closed) return true;
        std::cerr << name << " NOT COMPARED: error '" << host.last_error()
                  << "' expected '', closed trades " << host.trade_count()
                  << " expected " << closed << '\n';
        return false;
    }
};

struct StopTurn final : source::PineStrategyHost {
    bool seed_long;
    double seed_units, stop;

    StopTurn(double capital, bool buy, double units, double level)
        : seed_long(buy), seed_units(units), stop(level) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 10;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0;
        config.slippage = 0;
        config.pyramiding = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(2);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("Seed", seed_long, omitted, omitted, seed_units);
        if (i == 1) strategy_entry("Turn", !seed_long, omitted, stop, 10);
        if (i == 3) strategy_close("Turn", "finish");
    }
};

bool stop_turn(double capital, bool seed_long, double units, double stop, bool called) {
    const Bar bars[] = {
        {100, 100, 100, 100, 1,  900'000},
        {100, 100, 100, 100, 1, 1'800'000},
        {100, 103,  98, 100, 1, 2'700'000},
        {100, 100, 100, 100, 1, 3'600'000},
        {100, 100, 100, 100, 1, 4'500'000},
    };
    StopTurn host(capital, seed_long, units, stop);
    host.run(bars, 5, "15", "15");
    Checks check{"stop turn with capital " + std::to_string(capital)};
    if (!check.ready(host, called ? 3 : 2)) return false;
    check.equal("seed covered by", host.get_trade(0).exit_id, "Turn");
    const auto last = host.get_trade(host.trade_count() - 1);
    check.equal("remaining lot", last.entry_id, "Turn");
    check.equal("final close", last.exit_comment, "finish");
    check.equal("units left for the close", last.qty, called ? 9 : 10);
    if (called) {
        // Rules 2 and 21: the first reply after the buy stop is at the high.
        const auto sale = host.get_trade(1);
        check.equal("lot", sale.entry_id, "Turn");
        check.equal("side", sale.is_long, !seed_long);
        check.equal("entry bar", sale.entry_bar_index, 2);
        check.equal("entry price", sale.entry_price, stop);
        check.equal("exit comment", sale.exit_comment, "Margin call");
        check.equal("units", sale.qty, 1);
        check.equal("exit bar", sale.exit_bar_index, 2);
        check.equal("exit price", sale.exit_price, 103);
    }
    return check.ok;
}

enum class Cancel { Standing, Sleeping, AllSleeping, Before, After, AllBefore, Early };

struct ShortStop final : source::PineStrategyHost {
    Cancel cancel;
    double stop;

    ShortStop(Cancel when, double level, bool whole) : cancel(when), stop(level) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.margin_long = config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        if (whole) set_syminfo_metadata("qty_step", 1);
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600");
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) {
            strategy_entry("S", false, omitted, omitted, 940);
            strategy_exit("X", "S", omitted, stop);
        }
        if (i == 1 && cancel == Cancel::Early) strategy_cancel("X");
        if (i == 2) {
            if (cancel == Cancel::Before) strategy_cancel("X");
            if (cancel == Cancel::AllBefore) strategy_cancel_all();
            strategy_entry("L", true);
            strategy_close("S", "Reverse to Long");
            if (cancel == Cancel::After) strategy_cancel("X");
        }
        if (i == 3 && cancel == Cancel::Sleeping) strategy_cancel("X");
        if (i == 3 && cancel == Cancel::AllSleeping) strategy_cancel_all();
    }
};

constexpr std::int64_t quarter(int i) { return 1736173800000LL + 900000LL * i; }

bool short_stop(double stop, bool whole) {
    const Bar bars[] = {
        {10, 10, 10, 10, 1, quarter(0)},
        {10, 10, 10, 10, 1, quarter(1)},
        {10, 10, 10, 10, 1, quarter(2)},
        {10.20, 10.20, 10.20, 10.20, 1, quarter(3)},
        {10.20, 10.34, 10.20, 10.20, 1, quarter(4)},
        {10.20, 10.50, 10.20, 10.20, 1, quarter(5)},
    };
    const std::string label = (whole ? "whole units at " : "continuous units at ")
                            + std::to_string(stop);
    const double first = whole ? 12 : 15.16441004;
    const double next = whole ? 80 : 67.94186260;
    const auto run = [&](ShortStop& host, const char* when, const ShortStop* reference) {
        Checks check{label + ", " + when};
        host.run(bars, 6, "15", "15");
        if (!check.ready(host, 2)) return false;
        const bool standing = host.cancel == Cancel::Standing;
        const double left = standing ? 0 : 940 - first - next;
        for (int i = 0; i < 2; ++i) {
            const Trade t = host.get_trade(i);
            const bool revived = i == 1 && standing;
            const double units = i == 0 ? first : (revived ? 940 - first : next);
            const int exit = i == 1 && !standing ? 5 : 4;
            check.equal("short", t.is_long, false);
            check.equal("entry", t.entry_id, "S");
            check.equal("entry time", t.entry_time, quarter(1));
            check.near("entry price", t.entry_price, 10);
            check.near("covered", t.qty, units);
            check.equal("exit time", t.exit_time, quarter(exit));
            check.near("exit price", t.exit_price, exit == 4 ? 10.34 : 10.50);
            check.near("result", t.pnl, -units * (exit == 4 ? 0.34 : 0.50));
            check.equal("exit", t.exit_id, revived ? "X" : "Close position order");
            if (!revived) check.equal("reason", t.exit_comment, "Margin call");
            if (reference) {
                const Trade ref = reference->get_trade(i);
                check.equal("same units", t.qty, ref.qty);
                check.equal("same result", t.pnl, ref.pnl);
                check.equal("same entry price", t.entry_price, ref.entry_price);
                check.equal("same exit price", t.exit_price, ref.exit_price);
            }
        }
        check.near("position", host.live_position_size(), -left);
        if (reference) check.equal("same position", host.live_position_size(),
                                   reference->live_position_size());
        const int rows = standing ? 2 : 3;
        if (host.report_trade_count() != rows) {
            std::cerr << check.name << " NOT COMPARED: report rows " << host.report_trade_count()
                      << " expected " << rows << '\n';
            return false;
        }
        if (!standing) {
            const auto mark = host.get_report_trade(2);
            check.equal("open at end", mark.open_at_end, true);
            check.near("open units", mark.qty, left);
        }
        return check.ok;
    };
    bool ok;
    {
        ShortStop standing(Cancel::Standing, stop, whole);
        ok = run(standing, "standing", nullptr);
    }
    ShortStop sleeping(Cancel::Sleeping, stop, whole);
    if (!run(sleeping, "cancel while asleep", nullptr)) return false;
    const auto cancelled = [&](Cancel form, const char* when) {
        ShortStop host(form, stop, whole);
        return run(host, when, whole ? nullptr : &sleeping);
    };
    ok &= cancelled(Cancel::AllSleeping, "cancel all while asleep");
    ok &= cancelled(Cancel::Before, "cancel before turn");
    ok &= cancelled(Cancel::After, "cancel after turn");
    ok &= cancelled(Cancel::AllBefore, "cancel all before turn");
    if (stop == 10.25) ok &= cancelled(Cancel::Early, "cancel on entry bar");
    return ok;
}

enum class Book { Long, Short, Slipped, Whole, Repeated, HalfExit, FullMargin };

struct SingleEntry final : source::PineStrategyHost {
    Book book;
    bool buy;
    double units;

    explicit SingleEntry(Book kind)
        : book(kind), buy(kind != Book::Short && kind != Book::HalfExit),
          units(kind == Book::FullMargin ? 1 : (buy ? 20 : 10)) {
        source::PineStrategyConfig config;
        config.initial_capital = book == Book::FullMargin ? 2000 : (book == Book::Slipped ? 1020 : 1000);
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = units;
        if (buy) config.margin_long = book == Book::FullMargin ? 100 : 50;
        else config.margin_short = 100;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0;
        config.slippage = book == Book::Slipped ? 2 : 0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(book == Book::FullMargin ? 0.0000001 : 0.01);
        if (book == Book::Whole || book == Book::FullMargin)
            set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0 || (book == Book::FullMargin && i == 2))
            strategy_entry(buy ? "L" : "S", buy, omitted, omitted, units);
        if (book == Book::FullMargin && i == 1) strategy_close("L", "finish");
        if (book == Book::HalfExit && i == 0)
            strategy_exit("Half", "S", omitted, 105, omitted, omitted, omitted, 50);
    }
};

bool cut_book(Book kind, const char* name) {
    std::vector<Bar> bars = {{100, 100, 100, 100, 1, start},
                             {100, 101, 95, 96, 1, start + 60000}};
    if (kind == Book::Short) {
        bars[0].low = 99;
        bars[1] = {100, 105, 99.5, 104, 1, start + 60000};
    } else if (kind == Book::Whole) {
        bars[1] = {100, 100.5, 93.9, 94, 1, start + 60000};
    } else if (kind == Book::Repeated) {
        bars.push_back({96, 97, 74, 76, 1, start + 120000});
    } else if (kind == Book::HalfExit) {
        bars[1] = {100, 105, 99, 104, 1, start + 60000};
    } else if (kind == Book::FullMargin) {
        bars = {{2000, 2000, 2000, 2000, 1, start},
                {2000, 2000, 2000, 2000, 1, start + 60000},
                {2000, 2000, 2000, 2000, 1, start + 120000},
                {2000, 2000, 1999.9999999, 2000, 1, start + 180000}};
    }
    SingleEntry host(kind);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    Checks check{name};
    const int closed = kind == Book::Repeated || kind == Book::FullMargin ? 2 : 1;
    if (!check.ready(host, closed)) return false;
    const int rows = kind == Book::Repeated ? 3 : 2;
    if (host.report_trade_count() != rows) {
        std::cerr << name << " NOT COMPARED: report rows " << host.report_trade_count()
                  << " expected " << rows << '\n';
        return false;
    }
    if (kind != Book::FullMargin)
        check.equal("marked remainder", host.get_report_trade(closed).open_at_end, true);
    const auto first = host.get_trade(0);
    if (kind == Book::HalfExit) {
        check.equal("only exit", first.exit_id, "Half");
        check.equal("covered", first.qty, 5);
        check.equal("remaining short", host.live_position_size(), -5);
    } else if (kind == Book::FullMargin) {
        const auto sale = host.get_trade(1);
        check.equal("ordinary close", first.exit_comment, "finish");
        check.equal("reason", sale.exit_comment, "Margin call");
        check.equal("exit", sale.exit_id, "Close position order");
        check.equal("entry bar", sale.entry_bar_index, 2);
        check.equal("exit bar", sale.exit_bar_index, 3);
        check.equal("units", sale.qty, 1);
        check.near("low", sale.exit_price, 1999.9999999);
        check.equal("flat", host.live_position_size(), 0);
    } else {
        check.equal("reason", first.exit_comment, "Margin call");
        check.equal("exit bar", first.exit_bar_index, 1);
        if (kind == Book::Slipped) {
            check.equal("exit", first.exit_id, "Close position order");
            check.near("units sold", first.qty, 2.56);
            check.near("slipped price", first.exit_price, 94.98);
            check.near("remaining long", host.live_position_size(), 17.44);
        } else if (kind == Book::Whole) {
            check.equal("exit", first.exit_id, "Close position order");
            check.equal("whole units sold", first.qty, 4);
            check.equal("remaining long", host.live_position_size(), 16);
        } else if (kind == Book::Repeated) {
            const auto second = host.get_trade(1);
            check.equal("second reason", second.exit_comment, "Margin call");
            check.equal("second bar", second.exit_bar_index, 2);
            check.equal("first low", first.exit_price, 95);
            check.equal("second low", second.exit_price, 74);
            check.near("first sale", first.qty, 4.21052628);
            check.near("second sale", second.qty, 1.70697032);
            check.near("remaining long", host.live_position_size(), 14.08250340);
        }
    }
    return check.ok;
}

enum class Lots { Matching, Returning, Global };

struct TwoShorts final : source::PineStrategyHost {
    Lots lots;
    std::vector<double> positions, exposure;

    explicit TwoShorts(Lots kind) : lots(kind) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.pyramiding = 2;
        config.commission_value = 0;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
    }

    void sell(const char* id) { strategy_entry(id, false, omitted, omitted, 40); }

    void protect(const char* id, const char* comment = "") {
        strategy_exit("X", id, omitted, 105, omitted, omitted, omitted, 100, comment, 40);
    }

    void turn(const char* buy, const char* held) {
        strategy_entry(buy, true);
        strategy_close(held, "Reverse to Long");
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        positions.push_back(live_position_size());
        if (lots != Lots::Matching) {
            const auto ledger = source_id_ledger_view();
            const auto entry = ledger.find(lots == Lots::Global ? "P" : "L");
            exposure.push_back(entry == ledger.end() ? 0 : entry->second);
        }
        if (lots == Lots::Global) {
            if (i == 0) sell("R");
            if (i == 1) protect("");
            if (i == 2) sell("P");
            if (i == 3) strategy_close("R", "Release anchor", 40);
            if (i == 4) sell("S");
            if (i == 8) turn("L", "S");
        } else if (lots == Lots::Returning) {
            if (i == 0) sell("L");
            if (i == 1) {
                protect("L", "original X");
                sell("R");
            }
            if (i == 5) {
                sell("L");
                protect("L", "same-stop reissue");
            }
            if (i == 6) strategy_close("R");
            if (i == 7) turn("B", "L");
        } else {
            if (i == 0) sell("S");
            if (i == 1) {
                protect("S");
                sell("S");
            }
            if (i == 5) turn("L", "S");
        }
    }

    double equity() const { return current_equity(); }
};

std::vector<Bar> daily_bars(Lots lots) {
    std::vector<Bar> bars;
    const auto add = [&](double o, double h, double l, double c) {
        const auto day = static_cast<std::int64_t>(bars.size());
        bars.push_back({o, h, l, c, 1, start + day * 86400000LL});
    };
    for (int i = 0; i < (lots == Lots::Global ? 6 : 3); ++i)
        add(100, 100.2, 99.8, 100);
    add(100, 105.2, 99.8, 105);
    add(105, 105.2, 104.8, 105);
    if (lots == Lots::Returning) {
        for (int i = 0; i < 3; ++i) add(100, 100.2, 99.8, 100);
    } else {
        add(105, 105.2, 104.8, 105);
    }
    add(160, 160.2, 159.8, 160);
    add(160, 160.2, 159.8, 160);
    add(160, 175, 159.8, 175);
    add(175, 175, 175, 175);
    add(175, 175, 175, 175);
    return bars;
}

void ordinary_close(Checks& check, const Trade& trade, int entry, int exit) {
    check.equal("ordinary lot", trade.entry_id, "R");
    check.equal("ordinary entry bar", trade.entry_bar_index, entry);
    check.equal("ordinary exit bar", trade.exit_bar_index, exit);
    check.equal("ordinary size", trade.qty, 40);
    check.equal("ordinary entry", trade.entry_price, 100);
    check.equal("ordinary exit", trade.exit_price, 100);
    check.equal("ordinary result", trade.pnl, 0);
}

bool two_shorts(Lots lots, const char* name) {
    const bool global = lots == Lots::Global;
    const bool returning = lots == Lots::Returning;
    const auto bars = daily_bars(lots);
    TwoShorts host(lots);
    host.run(bars.data(), static_cast<int>(bars.size()), "1D", "");
    Checks check{name};
    const int needed = returning ? 4 : (global ? 2 : 1);
    if (!host.last_error().empty() || host.positions.size() != bars.size()
        || host.trade_count() < needed) {
        std::cerr << name << " NOT COMPARED: error '" << host.last_error()
                  << "' expected '', observations " << host.positions.size() << " expected "
                  << bars.size() << ", closed trades " << host.trade_count()
                  << " expected at least " << needed << '\n';
        return false;
    }
    const auto first = host.get_trade(global ? 1 : 0);
    check.equal("first short", first.is_long, false);
    check.equal("first stop", first.exit_id, "X");
    check.equal("first lot", first.entry_id, global ? "P" : (returning ? "L" : "S"));
    check.equal("first entry bar", first.entry_bar_index, global ? 3 : 1);
    check.equal("first exit bar", first.exit_bar_index, global ? 6 : 3);
    check.equal("first entry price", first.entry_price, 100);
    check.equal("first exit price", first.exit_price, 105);
    check.equal("first quantity", first.qty, 40);
    check.equal("flat at end", host.live_position_size(), 0);
    if (global) {
        const double positions[] = {0, -40, -40, -80, -40, -80};
        for (int i = 0; i < 6; ++i)
            check.equal("position before stop", host.positions[i], positions[i]);
        check.equal("before the second short opens", host.exposure[2], 0);
        for (int i = 3; i <= 5; ++i) check.equal("second short", host.exposure[i], 40);
        check.equal("after the second short closes", host.exposure[7], 0);
        ordinary_close(check, host.get_trade(0), 1, 4);
    } else {
        check.equal("two open shorts", host.positions[2], -80);
    }
    if (returning) {
        check.equal("first comment", first.exit_comment, "original X");
        check.equal("first exposure", host.exposure[2], 40);
        check.equal("after first stop", host.positions[4], -40);
        check.equal("name absent", host.exposure[4], 0);
        check.equal("other lot still open", host.positions[5], -40);
        check.equal("both open again", host.positions[6], -80);
        check.equal("name returns", host.exposure[6], 40);
        check.equal("after turn refused", host.positions[9], -40);
        ordinary_close(check, host.get_trade(1), 2, 7);
        check.equal("closed trades", host.trade_count(), 4);
        const auto call = host.get_trade(2);
        const auto stop = host.get_trade(3);
        check.equal("forced cover", call.exit_comment, "Margin call");
        check.equal("revived stop", stop.exit_id, "X");
        for (const auto* part : {&call, &stop}) {
            check.equal("returning short", part->is_long, false);
            check.equal("returning lot", part->entry_id, "L");
            check.equal("returning entry bar", part->entry_bar_index, 6);
            check.equal("returning entry price", part->entry_price, 100);
            check.equal("exit at the high", part->exit_bar_index, 10);
            check.equal("cover price", part->exit_price, 175);
        }
        check.near("final equity", host.equity(), 6800);
    }
    return check.ok;
}

} // namespace

int main() {
    bool ok = stop_turn(2035, false, 10, 101, true);
    ok &= stop_turn(2000, true, 9, 99, true);
    ok &= stop_turn(2060, false, 10, 101, false);
    ok &= stop_turn(2030, false, 10, 101, true);
    ok &= short_stop(10.25, true);
    ok &= short_stop(10.15, true);
    ok &= short_stop(10.25, false);
    ok &= cut_book(Book::Long, "leveraged long");
    ok &= cut_book(Book::Short, "short at the high");
    ok &= cut_book(Book::Slipped, "two ticks of slippage");
    ok &= cut_book(Book::Whole, "whole units");
    ok &= cut_book(Book::Repeated, "successive lows");
    ok &= cut_book(Book::HalfExit, "partial cover before the look");
    ok &= cut_book(Book::FullMargin, "full margin at a later low");
    ok &= two_shorts(Lots::Matching, "two shorts with the same name");
    ok &= two_shorts(Lots::Returning, "a name returns while another short remains");
    ok &= two_shorts(Lots::Global, "a global stop on distinct short lots");
    return ok ? 0 : 1;
}
