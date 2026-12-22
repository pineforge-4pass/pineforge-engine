// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"

namespace pineforge::batch {
void Replay::verify(const string& path, const Options& o, const Library& lib, pf_strategy_t state) {
    const auto wire = scan(path, "pf-report-replay", o.identity, [&](char tag, Value&& row) {
        if (tag == 'S') scalars = std::move(row);
        else if (tag == 'R') trades.append(row.dump());
        else if (tag == 'Q') equity.append(row.dump());
        else throw std::runtime_error("unknown replay record");
    });
    check(wire.counts['S'] == 1, "missing or duplicate replay scalars");
    binding = wire.trailer.get("base_sha256").value;
    auto compare = [&](const char* key, double expected) {
        // Two missing values agree; a missing value never agrees with a number.
        const double actual = scalars.at(key).reported();
        check(std::isfinite(expected) ? !std::memcmp(&actual, &expected, sizeof actual) : std::isnan(actual),
              string("replay scalar mismatch: ") + key);
    };
    compare("initial_capital", PF_BATCH_API(lib, strategy_initial_capital)(state));
    compare("pointvalue", PF_BATCH_API(lib, strategy_report_pointvalue)(state));
    compare("net_profit_sum", PF_BATCH_API(lib, strategy_net_profit_sum)(state));
    trades.rewind();
    equity.rewind();
}

void Replay::join_trade(Value& trade, std::size_t index) {
    auto row = trades.read();
    check(row.at("n").integer() == static_cast<int64_t>(index+1) &&
          row.at("settlement_index").null() == trade.at("open_at_end").yes(),
          "replay trade alignment mismatch");
    trade["settlement_index"] = row.at("settlement_index");
    Value recut;
    if (!row.at("parent_id").null()) {
        recut = object();
        for (std::size_t i = 2; i < row.keys.size(); ++i)
            recut[row.keys[i]] = std::move(row.items[i]);
    }
    trade["recut"] = std::move(recut);
}
void Replay::join_equity(Value& point, std::size_t index) {
    auto row = equity.read();
    check(row.at("point_index").integer() == static_cast<int64_t>(index) &&
          row.at("time_ms").integer() == point.at("time_ms").integer(),
          "replay equity alignment mismatch");
    auto term = row.at("equity_term").reported();
    const auto& basis = row.at("equity_basis").value;
    if (basis == "anchor") {
        check(index == 0 && row.at("settlement_count").null() && row.at("net_profit_sum").null()
              && term == 0 && !std::signbit(term), "invalid replay anchor");
    } else {
        check((basis == "kernel_open" || basis == "range_end" || basis == "terminal_quote")
              && row.at("settlement_count").integer() >= 0, "invalid replay basis");
        auto net = row.at("net_profit_sum").reported();
        check(net != 0 || !std::signbit(net), "invalid replay sum");
    }
    for (std::size_t i = 2; i < row.keys.size(); ++i)
        point[row.keys[i]] = std::move(row.items[i]);
}
} // namespace pineforge::batch
