// SPDX-License-Identifier: Apache-2.0
#include <pineforge/checked_settings.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "fx_chart_bar_factor_fixture.hpp"
#include "report_modes_fix_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
constexpr auto ticket = CommissionType::CASH_PER_ORDER;
constexpr auto contract = CommissionType::CASH_PER_CONTRACT;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000;
constexpr std::int64_t minute = 60000;
constexpr auto close_all = "Close position order";
constexpr auto forced = "Margin call";
int failures = 0;

template<class A, class B>
bool require(const std::string& name, const char* field, const A& actual, const B& expected) {
    if (actual == expected) return true;
    std::cerr << "NOT COMPARED " << name << ": " << field << " expected " << expected
              << ", got " << actual << '\n';
    ++failures;
    return false;
}

bool completed(const std::string& name, const Host& host) {
    return require(name, "run status", host.last_run_status(), 0)
        && require(name, "run error", host.last_error(), std::string{});
}

struct Terms {
    CommissionType fee;
    double percent;
    int lots;
    double margin = 25;
    double point = 1;
};

Bar move(double open, double close) {
    return {open, std::max(open, close), std::min(open, close), close, 0, 0};
}

Bar flat(double price) { return move(price, price); }

template<class Calls>
class CashBook final : public Host {
public:
    CashBook(const Terms& t, const Calls& calls) : calls_(calls) {
        const bool whole = t.point == 50;
        source::PineStrategyConfig config;
        config.initial_capital = whole ? 1e9 : 100000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = t.percent;
        config.pyramiding = t.lots;
        config.margin_long = config.margin_short = t.margin;
        config.process_orders_on_close = false;
        config.slippage = 0;
        config.commission_type = static_cast<int>(t.fee);
        config.commission_value = t.fee == ticket ? (whole ? 1e6 : 1000) : (whole ? 1000 : 20);
        configure_pine_strategy(config);
        set_syminfo_mintick(whole ? 0.25 : 0.01);
        set_syminfo_pointvalue(t.point);
        set_syminfo_metadata("qty_step", whole ? 1.0 : 0.0001);
    }

    void on_source_bar(const Bar& bar) override { calls_(*this, pine_bar_index(), bar); }

private:
    const Calls& calls_;
};

struct Sale {
    const char* entry;
    int first, last;
    double entry_price, exit_price;
    double signed_units, fees;
    const char* exit = close_all;
};

template<class Calls>
void check_cash(const Terms& terms, std::vector<Bar> bars, const Calls& calls,
                const std::vector<Sale>& sales, double split_size = 0) {
    const std::string name = std::string(sales.front().entry)
        + (terms.fee == ticket ? " per order " : " per contract ")
        + std::to_string(static_cast<int>(terms.percent)) + "% at point value "
        + std::to_string(static_cast<int>(terms.point));
    for (std::size_t i = 0; i < bars.size(); ++i) bars[i].timestamp = start + i * 15 * minute;
    CashBook<Calls> host(terms, calls);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!completed(name, host)
        || !require(name, "closed trades", host.trade_count(), static_cast<int>(sales.size())))
        return;

    double split = 0;
    for (int i = 0; i < host.trade_count(); ++i) {
        const auto trade = host.get_trade(i);
        const auto& sale = sales[i];
        if (split_size && trade.entry_id == sales[1].entry) split += trade.qty;
        const char* id = strategy_closed_trade_exit_id(&host, i);
        const std::string exit = trade.exit_comment == forced ? forced : (id ? id : "");
        const auto first = start + sale.first * 15 * minute;
        const auto last = start + sale.last * 15 * minute;
        const double gross = (sale.exit_price - sale.entry_price) * sale.signed_units * terms.point;
        const double net = gross - sale.fees;
        if (trade.entry_id == sale.entry && exit == sale.exit
            && trade.is_long == (sale.signed_units > 0)
            && trade.entry_time == first && trade.exit_time == last
            && trade.entry_price == sale.entry_price && trade.exit_price == sale.exit_price
            && std::abs(trade.qty - std::abs(sale.signed_units)) < 1e-9
            && std::abs(trade.commission - sale.fees) < 1e-8
            && std::abs(trade.pnl - net) < 1e-8) continue;
        std::cerr << "FAIL " << name << " row " << i << ": expected " << sale.entry << " to "
                  << sale.exit << ' ' << sale.signed_units << " at " << first << ':'
                  << sale.entry_price << " to " << last << ':' << sale.exit_price
                  << " fee " << sale.fees << " net " << net << ", got " << trade.entry_id
                  << " to " << exit << ' ' << (trade.is_long ? trade.qty : -trade.qty)
                  << " at " << trade.entry_time << ':' << trade.entry_price << " to "
                  << trade.exit_time << ':' << trade.exit_price << " fee " << trade.commission
                  << " net " << trade.pnl << '\n';
        ++failures;
    }
    if (split_size && std::abs(split - split_size) > 1e-9) {
        std::cerr << "FAIL " << name << " split: expected " << split_size << ", got " << split << '\n';
        ++failures;
    }
}

// At each signal close the favorable move pays exactly the opening fee.
struct Entry {
    Terms terms;
    double signal, improvement, units;
};

constexpr Entry entries[] = {
    {{ticket, 50, 3}, 980, 20, 50},
    {{ticket, 100, 3}, 990, 10, 100},
    {{contract, 50, 3}, 980, 20, 50},
    {{contract, 100, 3}, 980, 20, 100},
    {{ticket, 200, 1}, 995, 5, 200},
    {{contract, 200, 1}, 980, 20, 200},
    {{ticket, 50, 2, 25, 50}, 9980, 20, 1000},
    {{contract, 50, 2, 25, 50}, 9980, 20, 1000},
};

void close_position(Host& host) {
    if (host.live_position_size() != 0) host.strategy_close_all();
}

void additions_share_one_closing_fee() {
    for (const auto& [terms, p, d, q] : entries) {
        const int count = terms.lots;
        if (count < 2) continue;
        const double fees = terms.point == 50
            ? (terms.fee == ticket ? 1500000 : 2000000)
            : (terms.fee == ticket ? 1333.3333333 : 40 * q);
        for (const int side : {1, -1}) {
            const char* names[] = {side > 0 ? "A1" : "B1", side > 0 ? "A2" : "B2",
                                   side > 0 ? "A3" : "B3"};
            const double open = p - side * d;
            const double exit = p + side * 10;
            std::vector<Bar> bars{flat(p)};
            std::vector<Sale> sales;
            for (int i = 0; i < count; ++i) {
                bars.push_back(move(open, p));
                sales.push_back({names[i], i + 1, count + 1, open, exit, side * q, fees});
            }
            bars.push_back(flat(exit));
            check_cash(terms, bars, [&](Host& host, int i, const Bar&) {
                if (i < count) host.strategy_entry(names[i], side > 0);
                if (i == count) close_position(host);
            }, sales);
        }
    }
}

void a_half_close_changes_the_next_size() {
    struct Cut {
        Terms terms;
        double signal, open, half, next, first_fee, remaining_fee, new_fee;
    };
    constexpr Cut cuts[] = {
        {{ticket, 50, 3}, 980, 960, 25, 49, 1500, 837.8378378, 1662.1621622},
        {{ticket, 100, 3}, 990, 980, 50, 99, 1500, 835.5704698, 1664.4295302},
        {{contract, 50, 3}, 980, 960, 25, 49.2647, 1000, 1000, 1970.588},
        {{contract, 100, 3}, 980, 960, 50, 99.0196, 2000, 2000, 3960.784},
    };
    for (const auto& c : cuts) {
        check_cash(c.terms, {flat(c.signal), move(c.open, c.signal), flat(1000), flat(1000),
                             flat(1020)}, [](Host& host, int i, const Bar&) {
            if (i == 0) host.strategy_entry("C1", true);
            if (i == 1) host.strategy_close("C1", "", missing, 50);
            if (i == 2) host.strategy_entry("C2", true);
            if (i == 3) close_position(host);
        }, {{"C1", 1, 2, c.open, 1000, c.half, c.first_fee, "Close entry(s) order C1"},
            {"C1", 1, 4, c.open, 1020, c.half, c.remaining_fee},
            {"C2", 3, 4, 1000, 1020, c.next, c.new_fee}});
    }
}

void one_lot_pays_two_fees() {
    for (const auto& [terms, p, d, q] : entries) {
        const double fees = terms.point == 50 ? 2000000 : (terms.fee == ticket ? 2000 : 40 * q);
        for (const int side : {1, -1}) {
            if (terms.point == 50 && side < 0) continue;
            const char* id = side > 0 ? "F1" : "G1";
            check_cash(terms, {flat(p), move(p - side * d, p), flat(p + side * 30)},
                       [&](Host& host, int i, const Bar&) {
                if (i == 0) host.strategy_entry(id, side > 0);
                if (i == 1) close_position(host);
            }, {{id, 1, 2, p - side * d, p + side * 30, side * q, fees}});
        }
    }
}

void a_turn_splits_one_ticket() {
    for (const auto& [terms, p, d, q] : entries) {
        const double fees = terms.point == 50
            ? (terms.fee == ticket ? 1500000 : 2000000)
            : (terms.fee == ticket ? 1500 : 40 * q);
        for (const int side : {1, -1}) {
            if (terms.point == 50 && side < 0) continue;
            const char* first = side > 0 ? "D1" : "E1";
            const char* next = side > 0 ? "D2" : "E2";
            check_cash(terms, {flat(p), move(p - side * d, p), flat(p), flat(p - side * 30)},
                       [&](Host& host, int i, const Bar&) {
                if (i == 0) host.strategy_entry(first, side > 0);
                if (i == 1) host.strategy_entry(next, side < 0);
                if (i == 2) close_position(host);
            }, {{first, 1, 2, p - side * d, p, side * q, fees, next},
                {next, 2, 3, p, p - side * 30, -side * q, fees}});
        }
    }
}

void plain_orders_reserve_cash() {
    for (const auto fee : {ticket, contract}) {
        const double fees = fee == ticket ? 1500 : 2000;
        check_cash({fee, 50, 1}, {flat(980), move(960, 980), move(960, 980), flat(990)},
                   [](Host& host, int i, const Bar&) {
            if (i == 0) host.strategy_order("O1", true, missing);
            if (i == 1) host.strategy_order("O2", true, missing);
            if (i == 2) close_position(host);
        }, {{"O1", 1, 3, 960, 990, 50, fees}, {"O2", 2, 3, 960, 990, 50, fees}});
        check_cash({fee, 50, 1}, {flat(980), move(1000, 980), flat(950)},
                   [](Host& host, int i, const Bar&) {
            if (i == 0) host.strategy_order("W1", false, missing);
            if (i == 1) close_position(host);
        }, {{"W1", 1, 2, 1000, 950, -50, 2000}});
    }
}

void priced_entries_size_at_the_level() {
    struct Level {
        const char* id;
        bool buy, limit;
        double signal, offset, end, exit;
    };
    constexpr Level levels[] = {
        {"M1", false, true, 977, 3, 981, 930},
        {"N1", true, false, 977, 3, 981, 1030},
        {"V1", false, false, 983, -3, 979, 930},
        {"K1", true, true, 983, -3, 979, 1030},
    };
    for (const auto fee : {ticket, contract}) {
        for (const auto& l : levels) {
            check_cash({fee, 50, 1}, {flat(l.signal), move(l.signal, l.end), flat(l.exit)},
                       [&](Host& host, int i, const Bar& bar) {
                if (i == 0) {
                    const double level = bar.close + l.offset;
                    host.strategy_entry(l.id, l.buy, l.limit ? level : missing,
                                        l.limit ? missing : level);
                }
                if (i == 1) close_position(host);
            }, {{l.id, 1, 2, 980, l.exit, l.buy ? 50.0 : -50.0, 2000}});
        }
    }
}

void a_named_exit_splits_fees_in_fifo_order() {
    const Terms terms{ticket, 50, 5, 100};
    for (bool specify : {true, false}) {
        const char* one = specify ? "L2A" : "L2B";
        const char* lot = specify ? "LA" : "LB";
        const char* next = specify ? "NA" : "NB";
        const char* exit = specify ? "XA" : "XB";
        check_cash(terms, {flat(970), flat(970), flat(970), move(1010, 970), flat(970), flat(1010)},
                   [&](Host& host, int i, const Bar& bar) {
            if (i == 0) host.strategy_entry(one, true, missing, missing, 1);
            if (i == 1) host.strategy_entry(lot, true);
            if (i == 2) {
                if (specify)
                    host.strategy_exit(exit, lot, bar.close * 0.9, missing, missing, missing,
                                       missing, 100, "", host.live_position_size() - 1);
                else
                    host.strategy_exit(exit, lot, bar.close * 0.9, missing);
            }
            if (i == 3) host.strategy_entry(next, true);
            if (i == 4) close_position(host);
        }, {{one, 1, 3, 970, 1010, 1, 1020, exit},
            {lot, 2, 3, 970, 1010, 49, 1960, exit},
            {lot, 2, 5, 970, 1010, 1, 39.60784314},
            {next, 4, 5, 970, 1010, 50, 1980.3921569}});
    }
    check_cash(terms, {flat(980), flat(980), flat(980), move(1040, 980), flat(980), flat(1020)},
               [](Host& host, int i, const Bar& bar) {
        if (i == 0) host.strategy_entry("LC", true);
        if (i == 1) host.strategy_entry("L2C", true, missing, missing, 1);
        if (i == 2) host.strategy_exit("XC", "LC", bar.close * 0.9, missing);
        if (i == 3) host.strategy_entry("NC", true);
        if (i == 4) close_position(host);
    }, {{"LC", 1, 3, 980, 1040, 50, 2000, "XC"},
        {"L2C", 2, 5, 980, 1020, 1, 1019.60784314},
        {"NC", 4, 5, 980, 1020, 50, 1980.3921569}});
}

void margin_orders(Host& host, int i, int cover) {
    if (i == 0) host.strategy_entry("P1", true);
    if (i == 2) host.strategy_entry("Q1", true);
    if (i == 4) host.strategy_entry("R1", false);
    if (i == 6) host.strategy_entry("T1", true);
    if (i == 7) host.strategy_entry("T2", false);
    if (i == cover + 1) host.strategy_entry("U1", true);
    if (i == 1 || i == 3 || i == 5 || i == cover || i == cover + 2) close_position(host);
}

void ticket_fees_at_full_margin() {
    check_cash({ticket, 100, 1, 100},
               {flat(990), flat(990), move(1010, 990), flat(1000), move(1025, 984),
                flat(984), move(964, 984), move(974, 984), move(984, 1000), flat(1100),
                flat(1400), move(1400, 1000), flat(1000), flat(1010)},
               [](Host& host, int i, const Bar&) { margin_orders(host, i, 10); },
               {{"P1", 1, 2, 990, 1010, 100, 2000},
                {"Q1", 3, 3, 1000, 1000, 4, 1040, forced},
                {"Q1", 3, 4, 1000, 1025, 96, 1960},
                {"R1", 5, 6, 984, 964, -100, 2000},
                {"T1", 7, 8, 974, 984, 100, 1500, "T2"},
                {"T2", 8, 8, 984, 1000, -12.8, 1064, forced},
                {"T2", 8, 9, 984, 1100, -32.1452, 1160.726, forced},
                {"T2", 8, 10, 984, 1400, -21.466, 1107.33, forced},
                {"T2", 8, 11, 984, 1400, -33.5888, 1167.944},
                {"U1", 12, 13, 1000, 1010, 66.5635, 2000}}, 100);
}

void contract_fees_at_full_margin() {
    check_cash({contract, 100, 1, 100},
               {flat(980), flat(980), move(1020, 980), flat(1000), move(1100, 1032),
                flat(1032), move(992, 1032), move(1012, 1032), flat(1000), flat(1050),
                move(1000, 980), flat(979), flat(1019)},
               [](Host& host, int i, const Bar&) { margin_orders(host, i, 9); },
               {{"P1", 1, 2, 980, 1020, 100, 4000},
                {"Q1", 3, 3, 1000, 1000, 8, 320, forced},
                {"Q1", 3, 4, 1000, 1100, 92, 3680},
                {"R1", 5, 6, 1032, 992, -100, 4000},
                {"T1", 7, 8, 1012, 1000, 100, 4000, "T2"},
                {"T2", 8, 8, 1000, 1000, -8, 320, forced},
                {"T2", 8, 9, 1000, 1050, -12.8, 512, forced},
                {"T2", 8, 10, 1000, 1000, -79.2, 3168},
                {"U1", 11, 12, 979, 1019, 95.36, 3814.40}}, 100);
}

class StopBook final : public Host {
public:
    StopBook() {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 10;
        config.commission_value = 0;
        config.margin_long = config.margin_short = 0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, missing, missing, 10);
        if (pine_bar_index() == 1) strategy_exit("X", "L", missing, 95);
    }
};

void the_last_child_crosses_the_stop() {
    const std::int64_t times[] = {0, 690000, 750000, 810000};
    const double rates[] = {1, 1.5, 2, 2.5};
    std::vector<Bar> bars;
    for (int i = 0; i < 14; ++i) bars.push_back(fx_rows::flat_at(i, 100));
    bars.push_back(fx_rows::bar_at(14, 100, 100, 94, 96));
    for (int i = 15; i < 20; ++i) bars.push_back(fx_rows::flat_at(i, 96));

    StopBook host;
    if (!require("late stop", "four rates", host.set_account_currency_fx_series(times, rates, 4),
                 true)) return;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "5", true, 4,
             MagnifierDistribution::ENDPOINTS);
    if (!completed("late stop", host) || !require("late stop", "trades", host.trade_count(), 1))
        return;
    const auto trade = host.get_trade(0);
    require("late stop", "entry", trade.entry_price, 100);
    require("late stop", "exit", trade.exit_price, 95);
    require("late stop", "entry time", trade.entry_time, 5 * minute);
    require("late stop", "exit time", trade.exit_time, 10 * minute);
    require("late stop", "units", trade.qty, 10);
}

class CurrencyBook final : public Host {
public:
    explicit CurrencyBook(const char* label, bool unknown = false)
        : declaration(label), unresolved(unknown) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("L", true, missing, missing, 1);
        if (i == 2) strategy_close("L");
        if (i == 4) {
            chart = syminfo_.currency;
            account = declaration == "NONE" ? chart : declaration;
            using Dir = CurrencyConversionDirection;
            strategy_convert_identity_or_warn(1, Dir::to_account, 0, account, bar.timestamp);
            strategy_convert_identity_or_warn(1, Dir::to_symbol, 1, account, bar.timestamp);
            booked = net_profit();
        }
    }

    const std::string declaration;
    const bool unresolved;
    std::string chart, account;
    double booked = missing;
};

enum class Rate { none, scalar, series };

void check_chart(CurrencyBook& host, const std::string& name, Rate rate,
                 const char* chart, const char* account) {
    if (!require(name, "chart setup", strategy_set_syminfo_string(&host, "currency", chart), 0))
        return;
    Bar bars[5];
    for (int i = 0; i < 5; ++i) {
        const double p = i < 2 ? 100 : 104;
        bars[i] = {p, p, p, p, 1, start + i * minute};
    }
    host.chart.clear();
    host.account.clear();
    host.booked = missing;
    host.run(bars, 5, "1", "1");
    if (!completed(name, host) || !require(name, "chart", host.chart, chart)
        || !require(name, "account", host.account, account)
        || !require(name, "closed trades", host.trade_count(), 1)) return;

    const auto trade = host.get_trade(0);
    require(name, "entry name", trade.entry_id, "L");
    require(name, "long", trade.is_long, true);
    require(name, "open at end", trade.open_at_end, false);
    require(name, "entry time", trade.entry_time, start + minute);
    require(name, "exit time", trade.exit_time, start + 3 * minute);
    require(name, "entry", trade.entry_price, 100);
    require(name, "exit", trade.exit_price, 104);
    require(name, "units", trade.qty, 1);
    require(name, "commission", trade.commission, 0);
    if (rate == Rate::none && host.account == host.chart) {
        require(name, "booked profit", host.booked, 4);
        require(name, "trade profit", trade.pnl, 4);
    }
}

void one_long_with_currency_inputs() {
    constexpr double value = 1.25;
    for (const std::string label : {"omitted", "NONE", "GBP", "EUR"}) {
        for (auto rate : {Rate::none, Rate::scalar, Rate::series}) {
            CurrencyBook host(label == "omitted" ? "NONE" : label.c_str());
            const auto name = label + (rate == Rate::none ? " no rate" :
                                       rate == Rate::scalar ? " scalar" : " series");
            if (rate == Rate::scalar
                && !require(name, "scalar", strategy_set_account_currency_fx_scalar(&host, value), 0))
                continue;
            if (rate == Rate::series && !require(name, "series",
                    strategy_set_account_currency_fx_series(&host, &start, &value, 1), 0))
                continue;
            check_chart(host, name, rate, "GBP", label == "EUR" ? "EUR" : "GBP");
            if (label == "GBP" && rate != Rate::none)
                check_chart(host, name + " second chart", rate, "EUR", "GBP");
        }
    }
    CurrencyBook host("EUR", true);
    if (require("unresolved", "scalar", strategy_set_account_currency_fx_scalar(&host, value), 0))
        check_chart(host, "unresolved", Rate::scalar, "GBP", "EUR");
}

bool start_replay(Host& host, const char* name) {
    const auto parent = std::filesystem::absolute("out");
    std::filesystem::create_directories(parent);
    auto directory = (parent / "equity-XXXXXX").string();
    if (!require(name, "replay directory", ::mkdtemp(directory.data()) != nullptr, true))
        return false;
    const auto path = directory + "/" + name + ".ndjson";
    return require(name, "replay", host.set_report_replay_v1(path.c_str(), "equity-terms"), 0);
}

class RangeBook final : public Host {
public:
    RangeBook() {
        source::PineStrategyConfig config;
        config.initial_capital = 0x1p53;
        config.default_qty_value = 1;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0 || i == 4) strategy_entry("lot", true);
        if (i == 2) strategy_close("lot");
    }
};

void the_close_and_the_mark_each_earn_one() {
    RangeBook host;
    if (!start_replay(host, "range")) return;
    std::vector<Bar> bars;
    for (double p : {100, 100, 101, 101, 100, 100, 101, 101}) {
        const auto time = start + static_cast<std::int64_t>(bars.size()) * minute;
        bars.push_back({p, p, p, p, 1, time});
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (!completed("range", host)) return;
    report_modes_fix::Report out;
    host.fill_report(&out.value);
    if (!require("range", "trades", out.value.trades_len, 2)
        || !require("range", "trade data", out.value.trades != nullptr, true)) return;
    const auto& closed = out.value.trades[0];
    const auto& marked = out.value.trades[1];
    require("range", "first open at end", closed.open_at_end, false);
    require("range", "second open at end", marked.open_at_end, true);
    require("range", "closed profit", closed.pnl, 1);
    require("range", "marked profit", marked.pnl, 1);
}

class QuoteBook final : public Host {
public:
    QuoteBook() {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_value = 2;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.1;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0 || i == 1) strategy_entry("open", true);
        if (i == 2) strategy_close("open", {}, 1);
    }
};

void a_partial_sale_leaves_two_lots_at_the_quote() {
    QuoteBook host;
    if (!start_replay(host, "quote")) return;
    std::vector<Bar> bars;
    for (int i = 0; i <= 60; ++i) {
        const double p = 100 + i * 0.125;
        bars.push_back({p, p + 0.25, p - 0.25, p + 0.125, 1, start + i * minute});
    }
    if (!require("quote", "setup", host.set_report_terminal_quote(bars.back().timestamp, 112), true))
        return;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
    if (!completed("quote", host)) return;
    report_modes_fix::Report out;
    host.fill_report(&out.value);
    if (!require("quote", "trades", out.value.trades_len, 3)
        || !require("quote", "trade data", out.value.trades != nullptr, true)) return;
    int marks = 0;
    for (int i = 0; i < out.value.trades_len; ++i)
        if (out.value.trades[i].open_at_end) ++marks;
    require("quote", "marks", marks, 2);
}
} // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() {
    return PF_CAPABILITIES_API_VERSION;
}

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t length) {
    return pineforge::checked_settings::boundary(error, length, [&] {
        const auto* host = dynamic_cast<CurrencyBook*>(static_cast<pineforge::BacktestEngine*>(handle));
        const bool resolved = host && !host->unresolved;
        const std::string label = resolved ? "\"currency." + host->declaration + "\"" : "null";
        pineforge::checked_settings::receipt(
            "{\"declarations\":{\"currency\":" + label +
            "},\"requests\":[],\"requirements\":{},\"unresolved\":[" +
            (resolved ? "" : "\"currency\"") + "],\"version\":1}", json, capacity, required);
    });
}

int main() {
    std::cerr << std::setprecision(17);
    additions_share_one_closing_fee();
    a_half_close_changes_the_next_size();
    one_lot_pays_two_fees();
    a_turn_splits_one_ticket();
    plain_orders_reserve_cash();
    priced_entries_size_at_the_level();
    a_named_exit_splits_fees_in_fifo_order();
    ticket_fees_at_full_margin();
    contract_fees_at_full_margin();
    the_last_child_crosses_the_stop();
    one_long_with_currency_inputs();
    the_close_and_the_mark_each_earn_one();
    a_partial_sale_leaves_two_lots_at_the_quote();
    return failures != 0;
}
