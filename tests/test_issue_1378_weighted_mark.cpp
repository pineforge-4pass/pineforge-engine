#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include "order_words.hpp"

#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;

constexpr Market market{1, 0.01};
constexpr double tick = market.tick;
// The tape also gives (OP - nearest integer) * 2^40. Its decimal OP
// column alone loses the low bits, even printing an integer in osr4.
constexpr double residual = 0x1p-40;

struct Bar {
    int open, high, low, close;
};

struct Entry {
    Steps units;
    Bar bar;
};

struct Book {
    double capital;
    int first_close;
    std::vector<Entry> entries;
    Steps held;
    double equity, profit;
    Bar next;
};

struct Trade {
    std::string id;
    Steps units;
    int price;
};

// Recorded on TradingView (capture osr1, round 20)
const Book two{6522200, 2937,
    {{-180000, {2937, 2940, 2931, 2935}}, {-30000, {2935, 2953, 2934, 2951}}},
    -210000, 6492199.9999999990, -30000 - 704 * residual, {2950, 2951, 2938, 2949}};

// Recorded on TradingView (capture osr2, round 20)
const Book three{13032300, 2945,
    {{-150000, {2946, 2947, 2936, 2937}}, {-140000, {2937, 2940, 2931, 2935}},
     {-130000, {2935, 2953, 2934, 2951}}},
    -420000, 12984399.9999999980, -47900 - 1088 * residual, {2950, 2951, 2938, 2949}};

// Recorded on TradingView (capture osr3, round 20)
const Book four{15863500, 2992,
    {{-60000, {2992, 3007, 2990, 3004}}, {-180000, {3004, 3005, 2993, 2994}},
     {-150000, {2995, 3000, 2990, 2999}}, {-120000, {3000, 3000, 2993, 2996}}},
    -510000, 15878799.9999999980, 15300 - 1354 * residual, {2995, 2998, 2991, 2994}};

// Recorded on TradingView (capture osr4, round 20)
const Book longs{7976800, 2852,
    {{190000, {2851, 2853, 2841, 2842}}, {40000, {2841, 2851, 2839, 2847}}},
    230000, 7971600.0000000000, -5200 - 34 * residual, {2846, 2852, 2842, 2845}};

// Recorded on TradingView (capture osr7, round 20)
const Book gap{10544800, 2854,
    {{-110000, {2854, 2859, 2851, 2851}}, {-170000, {2851, 2852, 2844, 2852}},
     {-60000, {2852, 2852, 2845, 2851}}},
    -340000, 10548699.9999999980, 3900 - 1244 * residual, {2852, 2866, 2849, 2864}};

// Recorded on TradingView (capture osr9, round 20)
const Book margin_two{6804100, 2937,
    {{-120000, {2938, 2938, 2929, 2929}}, {-110000, {2929, 2937, 2927, 2937}}},
    -230000, 6796499.9999999990, -7600 - 603 * residual, {2937, 2946, 2937, 2945}};

// Recorded on TradingView (capture osr10, round 20)
const Book margin_three{7993400, 2934,
    {{-80000, {2934, 2941, 2930, 2937}}, {-30000, {2938, 2938, 2929, 2929}},
     {-160000, {2929, 2937, 2927, 2937}}},
    -270000, 7978499.9999999990, -14900 - 804 * residual, {2937, 2946, 2937, 2945}};

// Recorded on TradingView (capture osr11, round 20)
const Book margin_four{15980000, 2931,
    {{-150000, {2930, 2936, 2928, 2934}}, {-140000, {2934, 2941, 2930, 2937}},
     {-130000, {2938, 2938, 2929, 2929}}, {-120000, {2929, 2937, 2927, 2937}}},
    -540000, 15956999.9999999980, -23000 - 1140 * residual, {2937, 2946, 2937, 2945}};

struct Replay final : Host {
    Account account;
    Machine machine;
    Run run;
    std::vector<Fill> fills;

    explicit Replay(double capital)
        : account(market, {capital}), machine(market, order_words::lot_rank, &account),
          run(machine, {}, *this) {}

    bool passed(double) override { return false; }
    void calculate(double, bool) override {}
    void filled(const Fill& fill) override {
        if (!fill.refused) fills.push_back(fill);
    }

    void bar(Bar b) {
        run.open(b.open * tick);
        const bool low_first = b.open - b.low <= b.high - b.open;
        run.move((low_first ? b.low : b.high) * tick);
        run.move((low_first ? b.high : b.low) * tick);
        run.close(b.close * tick);
    }

    void enter(const std::string& id, Steps units, int stop = 0) {
        const Price price = stop ? Price{Price::Stop, stop * tick} : Price{};
        machine.entry({id, id}, units > 0 ? Side::Buy : Side::Sell, std::abs(units), 4, price);
    }
};

bool check(int n, const Book& book, Steps request, int stop,
           const std::vector<Trade>& expected, Steps end) {
    Replay replay(book.capital);
    replay.run.jump_to_close(book.first_close * tick);
    for (std::size_t i = 0; i < book.entries.size(); ++i) {
        const auto& entry = book.entries[i];
        replay.enter("L" + std::to_string(i), entry.units);
        replay.bar(entry.bar);
    }
    const auto& lots = replay.account.state().lots;
    const auto count = book.entries.size();
    if (lots.size() != count || replay.fills.size() != count || replay.machine.held() != book.held) {
        std::cerr << "osr" << n << " NOT COMPARED: lots " << lots.size() << '/' << count
                  << " fills " << replay.fills.size() << '/' << count
                  << " held " << replay.machine.held() << '/' << book.held << '\n';
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto& want = book.entries[i];
        if (lots[i].steps != want.units || lots[i].price != want.bar.open * tick) {
            std::cerr << "osr" << n << " NOT COMPARED: L" << i << ' ' << lots[i].steps
                      << '@' << lots[i].price << " expected " << want.units << '@'
                      << want.bar.open * tick << '\n';
            return false;
        }
    }

    // No closed trades or fees: the same book with zero capital reads OP
    // directly, before adding capital rounds away part of the result.
    Account open(market, {});
    open.restore(replay.account.state());
    const double here = book.entries.back().bar.close * tick;
    const double equity = replay.account.equity(here);
    const double profit = open.equity(here);
    bool ok = equity == book.equity && profit == book.profit;
    if (!ok)
        std::cerr << "osr" << n << " FAIL: E " << equity << '/' << book.equity
                  << " OP " << profit << '/' << book.profit << '\n';

    replay.fills.clear();
    if (request) replay.enter("R", request, stop);
    replay.bar(book.next);
    if (replay.machine.held() != end) {
        std::cerr << "osr" << n << " FAIL: position " << replay.machine.held() << '/' << end << '\n';
        ok = false;
    }
    if (replay.fills.size() != expected.size()) {
        std::cerr << "osr" << n << " NOT COMPARED: next bar fills " << replay.fills.size()
                  << '/' << expected.size() << '\n';
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& fill = replay.fills[i];
        const auto& want = expected[i];
        const auto id = fill.margin ? "MC" : fill.terms.key;
        const Steps units = fill.side == Side::Buy ? fill.steps : -fill.steps;
        if (id != want.id || units != want.units || fill.price != want.price * tick) {
            std::cerr << "osr" << n << " FAIL: fill " << i << ' ' << id << ' ' << units
                      << '@' << fill.price << " expected " << want.id << ' ' << want.units
                      << '@' << want.price * tick << '\n';
            ok = false;
        }
    }
    return ok;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    // Recorded on TradingView (capture osr1, round 20)
    bool ok = check(1, two, 220000, 0, {{"R", 210000, 2950}}, 0);
    // Recorded on TradingView (capture osr2, round 20)
    ok &= check(2, three, 440000, 0, {{"R", 420000, 2950}}, 0);
    // Recorded on TradingView (capture osr3, round 20)
    ok &= check(3, four, 530000, 0, {{"R", 510000, 2995}}, 0);
    // Recorded on TradingView (capture osr4, round 20)
    ok &= check(4, longs, -280000, 0, {{"R", -510000, 2846}, {"MC", 4640, 2852}}, -275360);
    // Recorded on TradingView (capture osr5, round 20)
    ok &= check(5, three, 439999, 0, {{"R", 859999, 2950}}, 439999);
    // Recorded on TradingView (capture osr6, round 20)
    ok &= check(6, three, 440001, 0, {{"R", 420000, 2950}}, 0);
    // Recorded on TradingView (capture osr7, round 20)
    ok &= check(7, gap, 370000, 0, {{"R", 340000, 2852}}, 0);
    // Recorded on TradingView (capture osr8, round 20)
    ok &= check(8, gap, 370000, 2854, {{"R", 340000, 2854}}, 0);
    // Recorded on TradingView (capture osr9, round 20)
    ok &= check(9, margin_two, 0, 0, {{"MC", 1, 2946}}, -229999);
    // Recorded on TradingView (capture osr10, round 20)
    ok &= check(10, margin_three, 0, 0, {{"MC", 1, 2946}}, -269999);
    // Recorded on TradingView (capture osr11, round 20)
    ok &= check(11, margin_four, 0, 0, {{"MC", 1, 2946}}, -539999);
    // Recorded on TradingView (capture osr12, round 20)
    ok &= check(12, gap, 369999, 0, {}, -340000);
    // Recorded on TradingView (capture osr13, round 20)
    ok &= check(13, gap, 369999, 2854, {}, -340000);
    return ok ? 0 : 1;
}
