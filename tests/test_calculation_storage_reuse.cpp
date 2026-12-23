// SPDX-License-Identifier: Apache-2.0
#include <orders/call.hpp>

#include <iostream>

using namespace pineforge::order_machine;

// A book with this many lots, each opened a step above the one before it.
void open_lots(pine::orders::Desk& book, std::size_t lots) {
    for (std::size_t i = 0; i < lots; ++i) {
        book.start_calculation(100.0 + i);
        book.order({"L", "L"}, Side::Buy, 1);
        book.jump(100.0 + i);
    }
    book.start_calculation(100.0 + lots);
}

bool resident(const pine::orders::Desk& book, const pineforge::CacheDefaults& policy, const char* what) {
    const auto usage = book.order_cache_usage();
    if (!usage.match.spilled && !usage.output.spilled) return true;
    std::cerr << "FAIL: " << what << " need more than " << policy.match_cache_bytes << " and "
              << policy.output_cache_bytes << " bytes: match " << usage.match.spilled << ", output "
              << usage.output.spilled << '\n';
    return false;
}

// An exit call can list all open lots. Many calls of one calculation need no more
// room for these lists than one call does.
int many_calls_of_one_calculation() {
    constexpr std::size_t lots = 64;
    pine::orders::Desk book({1, 1});
    pineforge::CacheDefaults policy;
    policy.match_cache_bytes = 64 * 1024;
    policy.output_cache_bytes = 16 * 1024;
    book.set_order_cache_policy(policy);
    open_lots(book, lots);
    for (int i = 0; i < 200; ++i) // the stop moves, so every call makes every exit anew
        book.exit({"X", "X"}, {}, pineforge::QuantityIntent::all(), {{Price::Stop, 50.0 + i % 2}});
    if (book.lots().size() != lots || book.exit_count() != lots) {
        std::cerr << "NOT COMPARED: lots " << book.lots().size() << '/' << lots << ", exits "
                  << book.exit_count() << '/' << lots << '\n';
        return 1;
    }
    return !resident(book, policy, "200 exit calls for 64 lots in one calculation");
}

// One call gives every lot a trail. A trail that ends lists none of those behind it, and a halt
// at a start leaves no list to the next halt: a bar needs room for each trail, not for each pair.
int many_trails_of_one_bar(const std::vector<Leg>& legs, double price, std::size_t leave, const char* what) {
    constexpr std::size_t lots = 512;
    pine::orders::Desk book({1, 1});
    pineforge::CacheDefaults policy;
    policy.match_cache_bytes = 2 * 1024 * 1024;
    policy.output_cache_bytes = 1024 * 1024;
    book.set_order_cache_policy(policy);
    open_lots(book, lots);
    book.exit({"X", "X"}, {}, pineforge::QuantityIntent::all(), legs);
    const auto exits = book.exit_count();
    const auto fills = book.point(price);
    std::size_t started = 0;
    for (const auto& lot : book.lots())
        for (const auto& exit : lot.exits) started += exit.trail.best.has_value();
    if (exits != lots || fills.size() != leave || started != lots - leave) {
        std::cerr << "NOT COMPARED: exits " << exits << '/' << lots << ", fills " << fills.size() << '/'
                  << leave << ", trails on their way " << started << '/' << lots - leave << '\n';
        return 1;
    }
    return !resident(book, policy, what);
}

int main() {
    pine::orders::Desk book({1, 1});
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
    if (many_calls_of_one_calculation()) return 1;
    // The stop takes every lot before a trail has started.
    if (many_trails_of_one_bar({{Price::Stop, 50}, {Price::Trail, 5000, false, 100}}, 50, 512,
                               "512 trails that end at one price")) return 1;
    return many_trails_of_one_bar({{Price::Trail, 1000, true, 500}}, 2000, 0,
                                  "512 trails that start on one way");
}
