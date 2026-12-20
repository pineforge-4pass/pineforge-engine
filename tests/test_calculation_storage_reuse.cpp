// SPDX-License-Identifier: Apache-2.0
#include <orders/call.hpp>

#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    pine::orders::Desk book({1, 1}, [](const auto&, auto, auto) { return 0; });
    pineforge::CacheDefaults policy;
    policy.match_cache_bytes = 64 * 1024;
    policy.output_cache_bytes = 16 * 1024;
    book.set_order_cache_policy(policy);

    // Each pair returns to flat. Keep the first sale through one more
    // purchase: its text and the lot it took must both remain readable.
    Fills sale;
    Ticket first = 0;
    for (int i = 0; i < 512; ++i) {
        book.start_calculation(100 + i);
        const bool buy = i % 2 == 0;
        const std::string id = buy ? "buy" : "sell";
        book.order({id, id}, buy ? Side::Buy : Side::Sell, 1);
        auto fills = book.jump(100 + i);
        if (fills.size() != 1 || book.held() != (buy ? 1 : 0)) {
            std::cerr << "NOT COMPARED: fills " << fills.size() << "/1, held "
                      << book.held() << '/' << (buy ? 1 : 0) << '\n';
            return 1;
        }
        if (i == 0) first = fills.front().lot;
        if (i == 1) sale = std::move(fills);
        if (i == 2) {
            const auto saved = sale.front();
            if (saved.terms.key != "sell" || saved.price != 101 || saved.taken.size() != 1
                || saved.taken[0].lot != first) return 1;
            sale = {};
        }
    }
    const auto usage = book.order_cache_usage();
    if (usage.match.spilled || usage.output.spilled) {
        std::cerr << "FAIL: expected resident work, spills: match " << usage.match.spilled
                  << ", output " << usage.output.spilled << '\n';
        return 1;
    }
}
