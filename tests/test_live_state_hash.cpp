// Equal books hash alike regardless of map insertion order. A single
// change to a retained position, order, risk counter or trade must show up.
#include "../src/source/order_link_run.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace pineforge::source {
struct OrderLinkTest {
    static auto& active(OrderLink& link) { return *link.run_; }
};
}  // namespace pineforge::source

namespace {
using namespace pineforge;
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

// Take member pointers through a derived type, then apply them to the
// scheduler's actual position view. No copy participates in the hash.
struct View : source::PineLanguageState {
    static constexpr auto bar = &View::pos_view_freeze_bar_;
    static constexpr auto side = &View::pos_view_frozen_side_;
    static constexpr auto units = &View::pos_view_frozen_qty_;
    static constexpr auto entries = &View::pos_view_frozen_entry_qty_;
};

class Probe final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {
        strategy_entry("L", true, std::numeric_limits<double>::quiet_NaN(), 110, 1);
    }

    template<class T>
    void vary(const char* name, T& field, T replacement) {
        const auto before = broker_state_hash();
        const auto saved = field;
        field = replacement;
        if (broker_state_hash() == before) {
            std::fprintf(stderr, "FAIL %s: hash unchanged\n", name);
            ++failures;
        }
        field = saved;
        CHECK(broker_state_hash() == before);
    }

    void check_view(Probe& other) {
        auto& view = scheduler_.language();
        vary("freeze bar", view.*View::bar, view.*View::bar + 1);
        vary("frozen side", view.*View::side, PositionSide::LONG);
        vary("frozen quantity", view.*View::units, 6.0);
        const auto before = broker_state_hash();
        auto& entries = view.*View::entries;
        entries = {{"A", 1}, {"B", 2}, {"C", 3}};
        other.scheduler_.language().*View::entries = {{"C", 3}, {"A", 1}, {"B", 2}};
        CHECK(broker_state_hash() != before);
        CHECK(broker_state_hash() == other.broker_state_hash());
        vary("frozen entry quantity", entries.at("B"), 4.0);
    }

    void check_working_order() {
        auto& desk = source::OrderLinkTest::active(link_).machine;
        CHECK(desk.orders().size() == 1);
        if (desk.orders().size() != 1) return;
        // The book is mutable. Change one field between hash reads and
        // restore it before the order can be used again.
        auto& order = const_cast<order_machine::Order&>(desk.orders().front());
        CHECK(order.price.kind == order_machine::Price::Stop);
        vary("stop price", order.price.level, 111.0);
        vary("working units", order.steps, order.steps + 1);
    }

    void check_risk() {
        auto& book = source::OrderLinkTest::active(link_);
        auto& risk = book.risk;
        risk.limits.fills_per_day = 1;
        const auto empty = broker_state_hash();
        risk.count_fill(0, 1000);
        const auto counted = broker_state_hash();
        CHECK(counted != empty);
        // One fill reaches the limit. The account look blocks further
        // orders without increasing the count a second time.
        order_machine::Due margin{};
        risk.passed(1000, false, false, margin, book.machine);
        CHECK(risk.fills() == 1 && risk.fills_reached());
        CHECK(broker_state_hash() != counted);

        risk.limits.losing_days = 2;
        const auto equity = risk.previous_close();
        risk.end_day(equity);
        const auto previous = broker_state_hash();
        risk.end_day(equity - 1);
        CHECK(broker_state_hash() != previous);
        CHECK(risk.losing_days() == 1);
        const auto loss = broker_state_hash();
        risk.end_day(equity - 1);
        CHECK(risk.losing_days() == 0);
        CHECK(broker_state_hash() != loss);
    }

    void check_trades() {
        const auto empty = broker_state_hash();
        trades_.push_back(Trade{});
        const auto inserted = broker_state_hash();
        CHECK(inserted != empty);
        trades_.modify(0, [](Trade& row) { row.pnl = 1.0; });
        native_closed_rows_amended(0);
        CHECK(broker_state_hash() != inserted);
    }
};
}  // namespace

int main() {
    const Bar bar{100, 100, 100, 100, 1, 0};
    Probe a, b;
    a.run(&bar, 1);
    b.run(&bar, 1);
    CHECK(a.last_error().empty() && b.last_error().empty());
    CHECK(a.broker_state_hash() == b.broker_state_hash());
    CHECK(a.broker_state_hash() != 0);
    a.check_view(b);
    a.check_working_order();
    a.check_risk();
    b.check_trades();
    return failures == 0 ? 0 : 1;
}
