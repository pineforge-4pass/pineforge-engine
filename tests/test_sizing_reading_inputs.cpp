#include "adapter_rule_inputs.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <limits>

namespace adapter_inputs {
struct Units { friend auto member(Units); };
struct Shape { friend auto member(Shape); };
template struct Access<Units, &Adapter::default_sizing_units>;
template struct Access<Shape, &Adapter::default_sizing_shape>;

struct SizingHost final : pineforge::source::PineStrategyHost {
    pineforge::source::PineStrategyConfig config;
    int observations = 0;

    SizingHost() {
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::CASH);
        config.default_qty_value = 100.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        qty_step_ = 0.0;
    }

    void on_source_bar(const pineforge::Bar&) override {
        // expected value waits for the reading
        constexpr std::optional<double> zero_price{}, negative_price{}, zero_fx{}, negative_fx{};
        constexpr std::optional<double> no_basis{}, no_quotient{}, signed_basis{}, signed_quotient{};
        pineforge::source::PineSizingSnapshot input;
        input.equity = config.initial_capital;
        const auto place = [&](double price, double fx) {
            input.price = price;
            input.fx = fx;
            return (adapter_.*member(Units{}))(input);
        };
        require(place(10, 1) == 10 && default_entry_qty(-10) == -10,
                "funded control did not reach both sizing paths");
        compare("zero price", place(0, 1), zero_price);
        compare("negative price", place(-10, 1), negative_price);
        compare("zero rate", place(10, 0), zero_fx);
        compare("negative rate", place(10, -1), negative_fx);

        config.default_qty_value = 0.0;
        adapter_.set_configuration(config);
        input.fx = 1.0;
        require(!(adapter_.*member(Shape{}))(input), "zero cash still has a sizing basis");
        compare("no placement basis", place(10, 1), no_basis);
        compare("no negative query basis", default_entry_qty(-10), signed_basis);

        // A positive budget and cost whose quotient underflows to zero.
        config.default_qty_value = std::numeric_limits<double>::min();
        adapter_.set_configuration(config);
        input.price = 0x1p54;
        const auto shape = (adapter_.*member(Shape{}))(input);
        require(shape && !native_sized_units(*shape, input.price, input.equity, input.fx),
                "positive basis did not reach an absent native quotient");
        compare("no placement quotient", place(input.price, 1), no_quotient);
        compare("no negative query quotient", default_entry_qty(-input.price), signed_quotient);
        ++observations;
    }
};
} // namespace adapter_inputs

int main() {
    adapter_inputs::SizingHost host;
    pineforge::Bar bar{};
    bar.open = bar.close = 10;
    bar.low = 9;
    bar.high = 11;
    bar.volume = 1;
    host.run(&bar, 1);
    adapter_inputs::require(host.last_error().empty() && host.observations == 1,
                            "sizing inputs need one completed calculation");
}
