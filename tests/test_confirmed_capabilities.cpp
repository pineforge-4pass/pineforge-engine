#include "capabilities.hpp"
#include <cassert>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using pineforge::live::Json;
using pineforge::live::parse_json;
using pineforge::live::require_close_only_capabilities;

int main() {
    auto legacy = parse_json(R"({"version":1,"declarations":{"calc_on_every_tick":false,"calc_on_order_fills":false,"process_orders_on_close":false,"use_bar_magnifier":false,"fill_orders_on_standard_ohlc":false,"backtest_fill_limits_assumption":0,"currency":"currency.NONE","timeframe":"","timeframe_gaps":true,"dynamic_requests":true,"calc_on_every_history_tick":false},"requests":[],"requirements":{"auxiliary_security_feeds":false,"native_security_feeds":false,"fx_curve":false,"recorded_series":false,"historical_probe_overrides":false,"intrabar_persistence":false},"unresolved":[]})");
    auto confirmed = parse_json(R"({"version":1,"requests":[],"orders":["entry:market"],"intrabar_persistence":false})");
    using Overrides = std::vector<std::pair<std::string, std::string>>;
    const auto admitted = [](const Json& base, const Json& proof, const std::string& period = "1",
                             bool proven_calendar = true, const Overrides& overrides = {}) {
        require_close_only_capabilities(base.dump(), proof.dump(), "bars", period, period,
                                        proven_calendar, overrides);
    };
    require_close_only_capabilities(legacy.dump());
    admitted(legacy, confirmed);
    auto future = confirmed;
    future.members["version"] = Json::number("2");
    admitted(legacy, future);
    int refusals = 0;
    const auto refused = [&](const Json& base, const Json& proof, const std::string& name,
                             const std::string& mode = "bars", const std::string& input_tf = "1",
                             const std::string& script_tf = "1", bool proven_calendar = true,
                             const Overrides& overrides = {}) {
        try {
            require_close_only_capabilities(base.dump(), proof.kind == Json::Kind::Null ? "" : proof.dump(),
                                            mode, input_tf, script_tf, proven_calendar, overrides);
            assert(false);
        } catch (const std::runtime_error& error) {
            assert(std::string(error.what()).find(name) != std::string::npos);
            ++refusals;
        }
    };
    auto request = parse_json(R"({"function":"request.security","symbol":"syminfo.tickerid","timeframe":"5","lookahead":"barmerge.lookahead_off","gaps":"barmerge.gaps_off","heikinashi":false,"feed":"chart"})");
    legacy.members["requests"].items = {request};
    request.members["expression"] = Json::string("close");
    confirmed.members["requests"].items = {request};
    admitted(legacy, confirmed);
    refused(legacy, Json{}, "request.security: the native stream does not yet reproduce the batch");
    refused(legacy, confirmed, "request.security (taken on closed bars only", "ticks");
    refused(legacy, confirmed, "request.security (the input period has to be the script's", "bars", "5");
    refused(legacy, confirmed, "request.security (the input period has to be the script's", "bars", "1", "15");
    refused(legacy, confirmed, "request.security (needs a market that is open round the clock", "bars", "1", "1", false);
    // The rule of docs/strategy-capabilities.md, "Confirmed-bar extension": every request.security
    // of the chart's own symbol whose period isn't below the chart's, with any expression, any gaps
    // and any number of them, on closed bars.
    const auto asking = [&](const std::string& field, const Json& value) {
        auto receipts = std::make_pair(legacy, confirmed);
        receipts.first.members["requests"].items[0].members[field] = value;
        receipts.second.members["requests"].items[0].members[field] = value;
        return receipts;
    };
    struct Period { const char* chart; Json requested; const char* refusal; };
    for (const auto& [chart, requested, refusal] : {
             Period{"1", Json::string("1"), nullptr}, Period{"1", Json::string("7"), nullptr},
             Period{"1", Json::string("240"), nullptr}, Period{"1", Json::string("D"), nullptr},
             Period{"1", Json::string("5D"), nullptr}, Period{"1", Json::string("W"), nullptr},
             Period{"1", Json::string("M"), nullptr}, Period{"1", Json::string(""), nullptr},
             Period{"1", Json::string("timeframe.period"), nullptr}, Period{"15", Json::string("15"), nullptr},
             Period{"15", Json::string("60"), nullptr}, Period{"D", Json::string("1D"), nullptr},
             Period{"W", Json::string("M"), nullptr},
             Period{"1", Json::string("30S"), "request.security.timeframe (30S is below the chart's 1"},
             Period{"15", Json::string("5"), "request.security.timeframe (5 is below the chart's 15"},
             Period{"W", Json::string("D"), "request.security.timeframe (D is below the chart's W"},
             Period{"1", Json::string("future"), "request.security.timeframe (a live run has to know the period before it starts: future"},
             Period{"1", Json::string("0"), "request.security.timeframe (a live run has to know the period before it starts"},
             Period{"1", Json{}, "request.security.timeframe (a live run has to know the period before it starts"}}) {
        const auto [base, proof] = asking("timeframe", requested);
        if (refusal)
            refused(base, proof, refusal, "bars", chart, chart);
        else
            admitted(base, proof, chart);
    }
    for (const auto& [field, value] : {std::make_pair("gaps", Json::string("barmerge.gaps_on")),
                                       std::make_pair("heikinashi", Json::boolean(true))}) {
        const auto [base, proof] = asking(field, value);
        admitted(base, proof);
        admitted(base, proof, "5");
    }
    for (const auto& feed : {"auxiliary", "recorded", "unpinned"}) {
        const auto [base, proof] = asking("feed", Json::string(feed));
        refused(base, proof, "request.security.feed (a live run has the chart's own bars and nothing else");
    }
    const auto [finer_base, finer_proof] = asking("function", Json::string("request.security_lower_tf"));
    refused(finer_base, finer_proof, "request.security_lower_tf (a live run has the chart's own bars and nothing else");
    const auto [early_base, early_proof] = asking("lookahead", Json::string("barmerge.lookahead_on"));
    refused(early_base, early_proof, "request.security.lookahead (a live run can't know a period's last price");
    // A receipt that names the expression and the orders is taken, and so is one that doesn't.
    for (const auto& expression : {Json::string("ta.ema(close,3)"), Json{}}) {
        auto proof = confirmed;
        proof.members["requests"].items[0].members["expression"] = expression;
        admitted(legacy, proof);
    }
    auto bare = confirmed;
    bare.members.erase("orders");
    bare.members["requests"].items[0].members.erase("expression");
    admitted(legacy, bare);
    auto several_base = legacy;
    auto several_proof = confirmed;
    several_base.members["requests"].items.push_back(several_base.at("requests").items.front());
    several_proof.members["requests"].items.push_back(several_proof.at("requests").items.front());
    admitted(several_base, several_proof);
    refused(several_base, confirmed, "receipt count disagreement");
    refused(legacy, several_proof, "receipt count disagreement");
    several_base.members["requirements"].members["intrabar_persistence"] = Json::boolean(true);
    several_proof.members["intrabar_persistence"] = Json::boolean(true);
    admitted(several_base, several_proof);
    several_base.members["declarations"].members["process_orders_on_close"] = Json::boolean(true);
    admitted(several_base, several_proof);
    auto disagreement = confirmed;
    disagreement.members["requests"].items[0].members["heikinashi"] = Json::boolean(true);
    refused(legacy, disagreement, "receipt disagreement");
    disagreement = confirmed;
    disagreement.members["version"] = Json::number("2");
    refused(legacy, disagreement, "request.security");
    legacy.members["requests"].items.clear();
    confirmed.members["requests"].items.clear();
    legacy.members["declarations"].members["process_orders_on_close"] = Json::boolean(true);
    // By the same place, orders on the close are taken on closed bars, on every chart period and in
    // a market with trading hours too.
    const std::string on_closed_bars =
        "process_orders_on_close (taken on closed bars only, from a library with the confirmed-bar receipt)";
    for (const auto& period : {"1", "15", "D"})
        admitted(legacy, confirmed, period);
    admitted(legacy, confirmed, "1", false);
    refused(legacy, Json{}, on_closed_bars);
    refused(legacy, confirmed, on_closed_bars, "ticks");
    refused(legacy, confirmed, on_closed_bars, "bars", "1", "5");
    admitted(legacy, confirmed, "1", true, {{"process_orders_on_close", "false"}, {"slippage", "1"}});
    legacy.members["declarations"].members["process_orders_on_close"] = Json::boolean(false);
    // An override that asks for them counts like the declaration.
    for (const auto& value : {"true", "1"}) {
        const Overrides overrides{{"process_orders_on_close", value}};
        admitted(legacy, confirmed, "1", true, overrides);
        refused(legacy, Json{}, on_closed_bars, "bars", "1", "1", true, overrides);
        refused(legacy, confirmed, on_closed_bars, "ticks", "1", "1", true, overrides);
    }
    refused(legacy, confirmed, "use_bar_magnifier", "bars", "1", "1", true, {{"use_bar_magnifier", "true"}});
    legacy.members["requirements"].members["intrabar_persistence"] = Json::boolean(true);
    confirmed.members["intrabar_persistence"] = Json::boolean(true);
    // On closed bars a bar is worked out once, so a varip lives from bar to bar on every period.
    for (const auto& period : {"1", "5", "15", "D"})
        admitted(legacy, confirmed, period);
    refused(legacy, Json{}, "intrabar_persistence");
    refused(legacy, confirmed, "intrabar_persistence", "ticks");
    refused(legacy, confirmed, "intrabar_persistence", "bars", "1", "5");
    refused(legacy, confirmed, "intrabar_persistence", "bars", "1", "1", false);
    std::cout << "confirmed capability policy: one rule for requests, varip on every period, orders on the close on closed bars, refusals=" << refusals << " PASS\n";
}
