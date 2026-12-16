#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <iostream>

namespace {
using namespace pineforge::order_machine;

struct Desk final : Host {
    Market market{1, 1};
    Account account{market, {40, 1, 0.05, 0.05, Terms::Percent, 10}};
    Machine machine{market, [](const auto&, auto, auto) { return 0u; }, &account};
    Run run{machine, {false, false, true}, *this};
    int calculations = 0;
    Steps during = 0;
    double equity = 0;
    Steps called = 0;

    bool passed(double) override { return false; }
    void filled(const Fill& fill) override {
        if (fill.margin && !fill.refused) called += fill.steps;
    }
    void calculate(double price, bool) override {
        if (++calculations == 1) {
            machine.place(machine.quote({"long", "long"}, Side::Buy, 2, {}, 1));
            return;
        }
        machine.place(machine.closing({"trim", "trim", From::ThisPoint}, {"long"},
                                      pineforge::QuantityIntent::units(1)));
        during = machine.held();
        equity = account.equity(price);
    }
};
} // namespace

int main() {
    // Derived: two units cost 20 in fees at rate one. At rate two
    // their margin is exactly the remaining 20. Closing one pays
    // another 20, leaving zero equity against 10 of margin.
    Desk desk;
    desk.run.open(100);
    desk.run.close(100);
    desk.account.rate(2);
    desk.run.open(100);
    desk.run.close(100);
    const auto rows = desk.account.closed();
    if (desk.calculations != 2 || desk.during != 2 || desk.equity != 20 || rows.empty()) {
        std::cerr << "NOT COMPARED: calculations " << desk.calculations << "/2, held "
                  << desk.during << "/2, equity " << desk.equity << "/20, closed rows "
                  << rows.size() << "/at least 1\n";
        return 1;
    }
    const auto& trim = rows.front();
    if (trim.entry_fee != 10 || trim.exit_fee != 20 || desk.called != 1
        || desk.machine.held() != 0 || rows.size() != 2) {
        std::cerr << "FAIL: partial fees " << trim.entry_fee << "/10 and " << trim.exit_fee
                  << "/20, margin sale " << desk.called << "/1, held " << desk.machine.held()
                  << "/0, closed rows " << rows.size() << "/2\n";
        return 1;
    }
    return 0;
}
