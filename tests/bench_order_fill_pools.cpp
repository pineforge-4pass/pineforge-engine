// An empty price visit needs no pool. A published row can outlive its machine.
#include <pineforge/order_machine.hpp>

#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>

namespace {
using namespace pineforge::order_machine;
constexpr int bars = 65536;

struct Walk final : Machine {
    Walk() : Machine({1, 0.25}, [](const std::string&, std::size_t, std::size_t) {
        return std::size_t{0};
    }) {
        place_price({"bid", "bid"}, Side::Buy, {Price::Limit, 98}, 1);
    }

    long owners() const { return match_pool().use_count(); }
};
} // namespace

int main() {
    std::int64_t retained = 0;
    double ns = 0;
    pineforge::order_machine::Fills filled;
    {
        Walk walk;
        const auto baseline = walk.owners();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < bars; ++i) {
            const auto open = walk.jump(100);
            const auto low = walk.extreme(99);
            const auto high = walk.extreme(102);
            const auto close = walk.point(101);
            const auto rows = open.size() + low.size() + high.size() + close.size();
            if (rows || walk.orders().size() != 1) {
                std::cerr << "NOT COMPARED bar=" << i << " fills=" << rows
                          << " expected=0 orders=" << walk.orders().size() << " expected=1\n";
                return 1;
            }
            retained += walk.owners() - baseline;
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        ns = std::chrono::duration<double, std::nano>(elapsed).count() / bars;
        filled = walk.jump(98);
    }
    if (filled.size() != 1) {
        std::cerr << "NOT COMPARED last fills=" << filled.size() << " expected=1\n";
        return 1;
    }
    const auto row = filled.front();
    if (row.terms.key != "bid" || row.price != 98 || row.opened != 1) {
        std::cerr << "NOT COMPARED last fill=" << row.terms.key << " at " << row.price
                  << " opening " << row.opened << " expected=bid at 98 opening 1\n";
        return 1;
    }
    std::cout << std::setprecision(12) << "ORDER_FILL_POOLS bars=" << bars
              << " match_owners_per_bar=" << double(retained) / bars << " expected=0 ns_per_bar=" << ns
              << (retained ? " FAIL\n" : " PASS\n");
    return retained ? 1 : 0;
}
