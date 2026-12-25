// SPDX-License-Identifier: Apache-2.0
#include <orders/call.hpp>

#include <iostream>
#include <string>

using namespace pineforge::order_machine;

// A book with this many lots, each opened a step above the one before it. Each has one unit, or
// `growing` one unit more than the one before it.
void open_lots(pine::orders::Desk& book, std::size_t lots, bool growing = false) {
    for (std::size_t i = 0; i < lots; ++i) {
        book.start_calculation(100.0 + i);
        book.order({"L", "L"}, Side::Buy, growing ? 1.0 + i : 1.0);
        book.jump(100.0 + i);
    }
    book.start_calculation(100.0 + lots);
}

bool resident(const Machine& book, const pineforge::CacheDefaults& policy, const char* what) {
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

// One price reaches the limits of a whole group: of waiting orders, or of the exits that one call
// has put on as many lots. Each fill goes over all members that are left and lowers them by its
// units. The first member has one unit and each of the others one more than the one before it, so
// each trades one. A price needs room for one list of the members, not for a list a fill: these
// would take more than 50 MB.
int a_group_at_one_price(bool exits, const char* what) {
    constexpr std::size_t members = 1000;
    const Group group{Group::Reduce, "G"};
    pine::orders::Desk book({1, 1});
    pineforge::CacheDefaults policy;
    policy.match_cache_bytes = 8 * 1024 * 1024;
    policy.output_cache_bytes = 4 * 1024 * 1024;
    book.set_order_cache_policy(policy);
    open_lots(book, exits ? members : 0, true);
    if (exits) {
        book.exit({"X", "X", 0, 0, From::NextPoint, group}, {}, pineforge::QuantityIntent::all(),
                  {{Price::Limit, 5000}});
    } else {
        for (std::size_t i = 0; i < members; ++i) {
            const auto id = std::to_string(i);
            book.order({id, id, 0, 0, From::NextPoint, group}, Side::Buy, 1.0 + i, {Price::Limit, 90});
        }
    }
    const auto waiting = exits ? book.exit_count() : book.orders().size();
    const auto fills = book.point(exits ? 5000 : 90);
    std::size_t of_one_unit = 0;
    for (const auto& fill : fills) of_one_unit += fill.steps == 1;
    if (waiting != members || fills.size() != members || of_one_unit != members) {
        std::cerr << "NOT COMPARED: " << what << ": waiting " << waiting << '/' << members << ", fills "
                  << fills.size() << '/' << members << ", of one unit " << of_one_unit << '/' << members << '\n';
        return 1;
    }
    return !resident(book, policy, what);
}

// A program's orders of one unit. Numbers name them.
struct Program : Machine {
    std::uint64_t sent = 0;
    Program() : Machine({1, 1}) {}
    void order(Side side, Price price) {
        const Name key(++sent);
        place(quote({key, key}, side, 1, price));
    }
    // It names no opening, so it is there for every lot.
    void close(Price price) {
        const Name key(++sent);
        place_price({key, key}, Side::Sell, price, 1, Scope{});
    }
};

// Each fill at one price ends a lot, and then it asks every close that names no opening whether that
// was its last lot. A price needs room for one list of these closes, not for a list a fill: these
// would take more than 12 MB. The other orders wait far below. Without them a fill goes over the
// whole book and makes no list.
int closes_that_each_fill_asks() {
    constexpr std::size_t sales = 2000, closes = 300, others = 4000;
    Program book;
    pineforge::CacheDefaults policy;
    policy.match_cache_bytes = 8 * 1024 * 1024;
    policy.output_cache_bytes = 4 * 1024 * 1024;
    book.set_order_cache_policy(policy);
    book.start_calculation(100);
    for (std::size_t i = 0; i <= sales; ++i) book.order(Side::Buy, {});
    const auto opened = book.jump(100).size();
    book.start_calculation(100);
    for (std::size_t i = 0; i < sales; ++i) book.order(Side::Sell, {Price::Stop, 90});
    for (std::size_t i = 0; i < closes; ++i) book.close({Price::Stop, 50});
    for (std::size_t i = 0; i < others; ++i) book.order(Side::Buy, {Price::Limit, 40});
    const auto fills = book.point(90);
    if (opened != sales + 1 || fills.size() != sales || book.lots().size() != 1
        || book.orders().size() != closes + others) {
        std::cerr << "NOT COMPARED: lots opened " << opened << '/' << sales + 1 << ", fills " << fills.size()
                  << '/' << sales << ", lots left " << book.lots().size() << "/1, orders left "
                  << book.orders().size() << '/' << closes + others << '\n';
        return 1;
    }
    return !resident(book, policy, "2000 fills at one price beside 300 closes");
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
    const int orders = a_group_at_one_price(false, "1000 orders of one group that fill at one price");
    const int exits = a_group_at_one_price(true, "1000 exits of one group that fill at one price");
    const int closes = closes_that_each_fill_asks();
    if (orders || exits || closes) return 1;
    // The stop takes every lot before a trail has started.
    if (many_trails_of_one_bar({{Price::Stop, 50}, {Price::Trail, 5000, false, 100}}, 50, 512,
                               "512 trails that end at one price")) return 1;
    return many_trails_of_one_bar({{Price::Trail, 1000, true, 500}}, 2000, 0,
                                  "512 trails that start on one way");
}
