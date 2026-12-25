// The host's own limits before a run: the count of fills it was given, and an
// amount in percent that stays beside a later one in cash.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(value) do {                                                        \
    ++checks;                                                                    \
    if (!(value)) {                                                              \
        ++failures;                                                              \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #value);           \
    }                                                                            \
} while (0)

class Fixture final : public source::PineStrategyHost {
public:
    void on_source_bar(const Bar&) override {}

    int most_fills() const { return adapter_.host_risk_config().max_intraday_filled_orders; }

    // The second amount of a limit is its percent.
    bool drawdown_is_percent() const {
        return adapter_.capture_replay_risk_config().drawdown.amounts[1].has_value();
    }
    bool intraday_loss_is_percent() const {
        return adapter_.capture_replay_risk_config().intraday_loss.amounts[1].has_value();
    }
};

void test_setter_keeps_the_count() {
    Fixture host;

    CHECK(host.most_fills() == 0);
    host.set_pine_risk_max_intraday_filled_orders(4);
    CHECK(host.most_fills() == 4);
}

void test_percent_flags_are_sticky() {
    Fixture host;

    host.set_pine_risk_max_drawdown(10.0, true);
    host.set_pine_risk_max_drawdown(500.0, false);
    CHECK(host.drawdown_is_percent());

    host.set_pine_risk_max_intraday_loss(10.0, true);
    host.set_pine_risk_max_intraday_loss(500.0, false);
    CHECK(host.intraday_loss_is_percent());
}

} // namespace

int main() {
    test_setter_keeps_the_count();
    test_percent_flags_are_sticky();
    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
