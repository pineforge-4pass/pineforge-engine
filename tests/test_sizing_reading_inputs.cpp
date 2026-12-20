#define PINEFORGE_VALUE_INVALID_SIZING_MARGIN_FIXTURES 1
#include <pineforge/source/pine_strategy_host.hpp>
#include "adapter_rule_inputs.hpp"
#include <orders/sizes.hpp>

#include <limits>
#include <optional>

namespace adapter_inputs {

constexpr std::optional<double> unread{};
struct Quotient { friend auto member(Quotient); };
template struct Access<Quotient, &Adapter::default_sizing_quotient>;

struct Reading {
    double placement, quote;
    double quotient;
    double zero_price, negative_price, zero_rate, negative_rate;
};

struct SizingHost final : pineforge::source::PineStrategyHost {
    pineforge::source::PineStrategyConfig config;
    double at;
    Reading result{};
    int observations = 0;

    SizingHost(double cash, double price) : at(price) {
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::CASH);
        config.default_qty_value = cash;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        qty_step_ = 0.0;
    }

    void on_source_bar(const pineforge::Bar&) override {
        require(fixture_configuration().default_qty_type == config.default_qty_type &&
                fixture_configuration().default_qty_value == config.default_qty_value,
                "run did not use the declared cash");
        pine::orders::Settings settings{1, 1, 1};
        settings.declare_size(pine::orders::SizeKind::Cash, config.default_qty_value);
        result = {place(at, 1), default_entry_qty(-at),
                  (adapter_.*member(Quotient{}))(input_at(at, 1), settings),
                  place(0, 1), place(-at, 1), place(at, 0), place(at, -1)};
        ++observations;
    }

    pineforge::source::PineSizingSnapshot input_at(double price, double fx) const {
        pineforge::source::PineSizingSnapshot input;
        input.equity = config.initial_capital;
        input.price = price;
        input.fx = fx;
        return input;
    }

    double place(double price, double fx) const {
        return fixture_default_sizing_units(input_at(price, fx));
    }
};

Reading observe(double cash, double price) {
    SizingHost host(cash, price);
    pineforge::Bar bar{};
    bar.open = bar.close = 10;
    bar.low = 9;
    bar.high = 11;
    bar.volume = 1;
    host.run(&bar, 1);
    require(host.last_error().empty() && host.observations == 1,
            "sizing inputs need one completed calculation");
    return host.result;
}
} // namespace adapter_inputs

int main() {
    using namespace adapter_inputs;
    const auto funded = observe(100.0, 10);
    const auto empty = observe(0.0, 10);
    constexpr double minimum = std::numeric_limits<double>::min();
    const auto tiny = observe(minimum, 0x1p54);
    const auto fraction = observe(minimum, 10);
    require(funded.placement == 10 && funded.quote == -10,
            "funded control did not reach both sizing paths");
    require(empty.quotient == 0, "zero cash bought units");
    require(tiny.quotient == 0, "positive quotient did not underflow");
    compare("zero price", funded.zero_price, unread);
    compare("negative price", funded.negative_price, unread);
    compare("zero rate", funded.zero_rate, unread);
    compare("negative rate", funded.negative_rate, unread);
    compare("no placement basis", empty.placement, unread);
    compare("no negative query basis", empty.quote, unread);
    compare("no negative query quotient", tiny.quote, unread);
    compare("no placement quotient", tiny.placement, unread);
    // Derived from rule 18c; no TradingView reading of these numbers
    require(funded.quotient == 10 && fraction.quotient > 0, "lost a representable quotient");
    // expectation corrected: +0 -> -0, because rule 18 restores the negative quote's sign after cutting.
    compare("less than one step", fraction.quote, std::optional<double>{-0.0});
}
