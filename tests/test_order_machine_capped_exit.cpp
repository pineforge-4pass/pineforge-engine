#include <orders/call.hpp>

#include <cstddef>
#include <initializer_list>
#include <iostream>

namespace {
using namespace pineforge::order_machine;
using Machine = pine::orders::Desk;

const Group shared{Group::Reduce, "pair"};

struct Case {
    Steps first_sell;
    Steps market_sell;
    const char* stop_key;
    Group stop_group;
    Steps exit_sell;
    Steps held;
};

// Balances follow from the recorded fills. Prices are synthetic.
const Case cases[] = {
    {6, 4, "stop", shared, 2, 3}, // programs 0, 5, 10, 15, 20; k=0
    {6, 5, "stop", shared, 3, 1}, // programs 1, 6, 11, 16, 21; k=1
    {8, 0, "sell", shared, 2, 7}, // programs 2, 7, 12, 17, 22; k=2
    {0, 4, "stop", shared, 5, 0}, // programs 3, 8, 13, 18, 23; k=3
    {6, 4, "stop", {},     2, 3}, // programs 4, 9, 14, 19, 24; k=4
};

bool check(const Case& row, double open) {
    Machine m({1, 1}, [](const auto&, auto, auto) { return std::size_t{0}; });
    m.start();
    const auto flat = m.held();
    m.order({"lot", "lot"}, Side::Buy, 10);
    const auto buys = m.jump(open);
    const auto held = m.held();

    m.start();
    if (row.first_sell) m.order({"sell", "sell"}, Side::Sell, row.first_sell);
    if (row.market_sell) m.order({"sell", "sell"}, Side::Sell, row.market_sell);
    // A stop with the same key replaces the sell but leaves its book entry.
    m.order({row.stop_key, row.stop_key, 0, 0, From::NextPoint, row.stop_group},
            Side::Sell, 1, {Price::Stop, open + 8});
    m.exit({"exit", "exit", 0, 0, From::NextPoint, shared}, {"lot"},
           pineforge::QuantityIntent::units(10), {{Price::Limit, open - 8}});
    const auto sells = m.jump(open + 1);
    const std::size_t stop = row.market_sell ? 1 : 0;
    if (buys.size() != 1 || sells.size() != stop + 2) {
        std::cerr << "NOT COMPARED: expected 1 opening fill and " << stop + 2
                  << " sales, got " << buys.size() << " and " << sells.size() << '\n';
        return false;
    }
    const auto sale = [&](std::size_t i, const char* key, Steps steps) {
        const auto& fill = sells[i];
        return fill.terms.key == key && fill.side == Side::Sell
            && fill.steps == steps && fill.price == open + 1;
    };
    if (flat != 0 || buys[0].terms.key != "lot" || buys[0].side != Side::Buy
        || buys[0].steps != 10 || buys[0].price != open || held != 10
        || (row.market_sell && !sale(0, "sell", row.market_sell))
        || !sale(stop, row.stop_key, 1) || !sale(stop + 1, "exit", row.exit_sell)
        || m.held() != row.held) {
        std::cerr << "expected buy 10, market sale " << row.market_sell << ", stop 1, exit "
                  << row.exit_sell << " and positions 0,10," << row.held << "; got";
        std::cerr << ' ' << buys[0].terms.key << ':' << buys[0].steps << '@' << buys[0].price;
        for (const auto& fill : sells)
            std::cerr << ' ' << fill.terms.key << ':' << fill.steps << '@' << fill.price;
        std::cerr << " and positions " << flat << ',' << held << ',' << m.held() << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    int program = 0;
    int status = 0;
    for (double open : {71., 83., 97., 109., 127.}) {
        for (const auto& row : cases) {
            if (!check(row, open)) {
                std::cerr << "failed program " << program << '\n';
                status = 1;
            }
            ++program;
        }
    }
    return status;
}
