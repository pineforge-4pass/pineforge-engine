// SPDX-License-Identifier: Apache-2.0
//
// What a close keeps in memory while it settles: a row for each lot that it cuts. The lots
// that stay as they are have none, so beside two hundred lots a close takes no more than
// beside four.
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace r4_test;
using Usage = order_machine::storage::SettlementUsage;

// Of a close of one lot, and of one that takes a lot and half of the next.
using Bytes = std::array<std::size_t, 2>;

Bytes bytes_of_native_closes(std::size_t lots) {
    Bytes bytes{};
    const auto close = [](Host& h, double units) {
        Usage usage;
        apply(h, put(h, tx(-units, "close")));
        return usage.stage_bytes;
    };
    Host host;
    host.calculation = [&](Host& h) {
        for (std::size_t i = 0; i < lots; ++i) apply(h, put(h, tx(1)));
        REQUIRE(h.lots().size() == lots);
        bytes = {close(h, 1), close(h, 1.5)};
        REQUIRE(h.lots().size() == lots - 2);
        CHECK(h.lots()[0].qty == .5 && h.lots()[1].qty == 1);
    };
    run(host, spec("rows of a close"), {10});
    completed(host);
    CHECK(host.calculations == 1);
    return bytes;
}

// The first close names the second lot, so it cuts in the middle of the book.
class Script final : public source::PineStrategyHost {
public:
    explicit Script(std::size_t lots) : lots_(lots) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", .5);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            for (std::size_t i = 0; i < lots_; ++i) strategy_order("L" + std::to_string(i), true, 1);
            break;
        case 1:
            usage_.emplace();
            strategy_close("L1");
            break;
        case 2:
            bytes_[0] = usage_->stage_bytes;
            usage_.reset();
            usage_.emplace();
            strategy_order("cut", false, 1.5);
            break;
        case 3:
            bytes_[1] = usage_->stage_bytes;
            usage_.reset();
            break;
        }
    }

    Bytes bytes() {
        std::vector<Bar> bars;
        for (int i = 0; i < 4; ++i) bars.push_back({10, 10, 10, 10, 1, T + i * 60000LL});
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        CHECK(last_error().empty());
        REQUIRE(trade_count() == 3);
        CHECK(get_trade(0).entry_id == "L1" && get_trade(1).entry_id == "L0" && get_trade(2).entry_id == "L2");
        CHECK(get_trade(2).qty == .5 && physical_position().lot_count == lots_ - 2);
        return bytes_;
    }

private:
    const std::size_t lots_;
    std::optional<Usage> usage_;
    Bytes bytes_{};
};

void same_rows(const Bytes& few, const Bytes& many) {
    for (std::size_t i = 0; i < few.size(); ++i) {
        std::printf("%s, close %zu: %zu bytes beside four lots, %zu beside two hundred\n", scenario, i + 1,
                    few[i], many[i]);
        CHECK(few[i] > 0 && many[i] == few[i]);
    }
}
} // namespace

int main() {
    test("native", [] { same_rows(bytes_of_native_closes(4), bytes_of_native_closes(200)); });
    test("script", [] { same_rows(Script(4).bytes(), Script(200).bytes()); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
