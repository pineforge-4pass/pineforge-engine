#include <pineforge/order_money.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <charconv>
#include <cstring>
#include <iostream>

namespace {
using namespace pineforge;
using namespace order_machine;
using ReadExponent = std::from_chars_result (*)(const char*, const char*, int&, int);
unsigned exponents, profits, quantities;

bool count(const char* work, unsigned got, unsigned expected) {
    if (got == expected) return true;
    std::cerr << (got ? "FAIL " : "NOT COMPARED ") << work << ": got " << got
              << ", expected " << expected << '\n';
    return false;
}

bool sizes() {
    // Each scientific decimal reads one exponent. Only the two sizes vary.
    exponents = 0;
    const Market market{0.03, 0.25};
    const auto a = whole_step_size(0.09, market.step);
    const auto b = whole_step_size(0.12, market.step);
    if (a.steps != 3 || b.steps != 4) {
        std::cerr << "NOT COMPARED: steps " << a.steps.value_or(-1) << "/3 "
                  << b.steps.value_or(-1) << "/4\n";
        return false;
    }
    return count("step and size exponents", exponents, 3);
}

bool orders() {
    Account account({1, 0.25}, {10000, 1, 0, 0, Terms::PerOrder, 1});
    account.booked({1, 2, 100, true, 0, 2, {}}, 0);
    const auto original = account.state();
    const Asked buy{false, Side::Buy, 1, 1, {}, 2, 101};
    const auto check = [](const char* where, double value, double expected) {
        if (value == expected) return true;
        std::cerr << "FAIL " << where << ": got " << value << ", expected " << expected << '\n';
        return false;
    };
    profits = 0;
    for (int i = 0; i < 2; ++i) {
        if (!check("sizing", account.equity(101), 10001)
            || !check("admission", account.asked(buy).units, 1)
            || !check("origin", account.equity(101), 10001)) return false;
    }
    if (!count("order marks", profits, 1)) return false;
    account.rate(2);
    if (!check("rate", account.equity(101), 10003)
        || !check("price", account.equity(102), 10007)) return false;
    profits = 0;
    account.look(102, 0);
    account.look(102, 0);
    if (!check("after halt", account.equity(102), 10007)) return false;
    if (!count("distinct halts", profits, 2)) return false;
    // A callback can read the book before the fee or the cut posts.
    double during = 0;
    const auto read = [&](double) { during = account.equity(102); };
    account.booked({2, 2, 102, true, 0, 2, {}}, 0, read);
    if (!check("before fee", during, 10007)
        || !check("posted fee", account.equity(102), 10006)) return false;
    account.booked({1, 2, 102, false, 0, 2, {}}, 0, read);
    if (!check("before profit", during, 9999)
        || !check("posted profit", account.equity(102), 10005)) return false;
    account.restore(original);
    return check("restored lots", account.equity(102), 10007);
}

struct Host final : source::PineStrategyHost {
    int seen = 0;
    void on_source_bar(const Bar&) override {
        if (seen == 0) strategy_order("buy", true, 1);
        if (seen == 3) strategy_order("sell", false, 1);
        ++seen;
    }
};

bool positions() {
    Host host;
    host.configure_pine_strategy({});
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_mintick(0.25);
    Bar input[6];
    for (int i = 0; i < 6; ++i)
        input[i] = {100, 102, 99, 101, 1, 1'704'067'200'000LL + i * 60'000LL};
    quantities = 0;
    host.run(input, 6, "1", "1");
    if (!host.last_error().empty() || host.seen != 6 || host.trade_count() != 1) {
        std::cerr << "NOT COMPARED: bars " << host.seen << "/6 trades " << host.trade_count()
                  << "/1 error " << host.last_error() << '\n';
        return false;
    }
    return count("host and book at flat, buy and sell", quantities, 6);
}
}

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_enter(void* function, void*) {
    if (function == reinterpret_cast<void*>(static_cast<ReadExponent>(&std::from_chars))) ++exponents;
    if (function == reinterpret_cast<void*>(&pineforge::order_machine::position_profit)) ++profits;
    if (function == reinterpret_cast<void*>(&pineforge::order_action::quantity_count)) ++quantities;
}

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_exit(void*, void*) {}

int main(int argc, char** argv) {
    if (argc == 2 && !std::strcmp(argv[1], "sizes")) return sizes() ? 0 : 1;
    if (argc == 2 && !std::strcmp(argv[1], "orders")) return orders() ? 0 : 1;
    if (argc == 2 && !std::strcmp(argv[1], "positions")) return positions() ? 0 : 1;
    return 2;
}
