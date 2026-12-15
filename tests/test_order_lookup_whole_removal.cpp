#include "order_words.hpp"

#include <orders/call.hpp>

#include <cstdint>
#include <iostream>
#include <map>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;

bool wick(int sell, const std::string& expected) {
    pine::orders::Desk m({1, 1}, order_words::lot_rank);
    // Recorded on TradingView (ANYROW reading): the probe opens one id per bar in this order, G first.
    const std::string ids = "GFUETDSCRBQAP";
    for (char name : ids) {
        const std::string id(1, name);
        m.start();
        m.entry({id, id}, Side::Buy, 2, ids.size());
        m.jump(100);
    }
    if (m.lots().size() != ids.size()) {
        std::cerr << "NOT COMPARED: expected " << ids.size() << " openings, got "
                  << m.lots().size() << '\n';
        return false;
    }
    if (sell) {
        m.start();
        m.order({"O", "O"}, Side::Sell, sell);
        m.jump(100);
    }

    std::map<std::uint64_t, std::string> owners;
    Steps remaining = 0;
    for (const auto& lot : m.lots()) {
        owners.emplace(lot.number, lot.id);
        if (lot.id == "G") remaining += lot.steps;
    }
    if (owners.size() != expected.size() || remaining != 2 - sell) {
        std::cerr << "NOT COMPARED: O=" << sell << ", expected " << expected.size()
                  << " lots and " << 2 - sell << " units of G before Wick, got "
                  << owners.size() << " lots and " << remaining << " units of G\n";
        return false;
    }
    m.start();
    m.exit({"Wick", "Wick"}, {}, QuantityIntent::all(), {{Price::Stop, 95}});
    // ANY lists the lots actually taken, in fill order.
    std::string actual;
    for (const auto& fill : m.point(95)) {
        if (fill.terms.key != "Wick") {
            std::cerr << "NOT COMPARED: expected Wick, got " << fill.terms.key << '\n';
            return false;
        }
        for (const auto& cut : fill.taken) actual += owners.at(cut.lot);
    }
    if (actual.size() != expected.size()) {
        std::cerr << "NOT COMPARED: O=" << sell << ", expected " << expected.size()
                  << " Wick rows, got " << actual.size() << '\n';
        return false;
    }
    if (actual == expected) return true;
    std::cerr << "O=" << sell << ", expected Wick " << expected << ", got " << actual << '\n';
    return false;
}
} // namespace

int main() {
    // Recorded on TradingView (ANYROW reading).
    const bool whole = wick(2, "ABCDEFPQRSTU");
    // Recorded on TradingView (ANYROW reading).
    const bool cut = wick(1, "PAQBRCSDTEUFG");
    // Recorded on TradingView (ANYROW reading).
    const bool absent = wick(0, "PAQBRCSDTEUFG");
    return whole && cut && absent ? 0 : 1;
}
