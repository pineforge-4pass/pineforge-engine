#include "capabilities.hpp"
#include <cassert>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using pineforge::live::Json;
using pineforge::live::parse_json;
using pineforge::live::require_close_only_capabilities;
using pineforge::live::require_requested_periods;

int main() {
    auto legacy = parse_json(R"({"version":1,"declarations":{"calc_on_every_tick":false,"calc_on_order_fills":false,"process_orders_on_close":false,"use_bar_magnifier":false,"fill_orders_on_standard_ohlc":false,"backtest_fill_limits_assumption":0,"currency":"currency.NONE","timeframe":"","timeframe_gaps":true,"dynamic_requests":true,"calc_on_every_history_tick":false},"requests":[],"requirements":{"auxiliary_security_feeds":false,"native_security_feeds":false,"fx_curve":false,"recorded_series":false,"historical_probe_overrides":false,"intrabar_persistence":false},"unresolved":[]})");
    auto confirmed = parse_json(R"({"version":1,"requests":[],"orders":["entry:market"],"intrabar_persistence":false})");
    using Overrides = std::vector<std::pair<std::string, std::string>>;
    // In some hours a requested bar can end before it has traded (docs/pages/mtf.md). The runner asks
    // the library for which periods. Here it is so for bars of 75 minutes.
    const auto ends_early = [](std::int64_t seconds) { return seconds == 75 * 60; };
    const auto admitted = [&](const Json& base, const Json& proof, const std::string& period = "1",
                              const Overrides& overrides = {}, bool tells_periods = false) {
        require_close_only_capabilities(base.dump(), proof.dump(), "bars", period, period,
                                        overrides, tells_periods, ends_early);
    };
    require_close_only_capabilities(legacy.dump());
    admitted(legacy, confirmed);
    auto future = confirmed;
    future.members["version"] = Json::number("2");
    admitted(legacy, future);
    int refusals = 0;
    const auto refused = [&](const Json& base, const Json& proof, const std::string& name,
                             const std::string& mode = "bars", const std::string& input_tf = "1",
                             const std::string& script_tf = "1", const Overrides& overrides = {},
                             bool tells_periods = false) {
        try {
            require_close_only_capabilities(base.dump(), proof.kind == Json::Kind::Null ? "" : proof.dump(),
                                            mode, input_tf, script_tf, overrides, tells_periods, ends_early);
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
    // The rule of docs/strategy-capabilities.md, "Confirmed-bar extension": every request.security
    // of the chart's own symbol whose period isn't below the chart's, with any expression, any gaps
    // and any number of them, on closed bars. Of the market it asks only whether a requested bar can
    // end before it has traded.
    const auto asking = [&](const std::string& field, const Json& value) {
        auto receipts = std::make_pair(legacy, confirmed);
        receipts.first.members["requests"].items[0].members[field] = value;
        receipts.second.members["requests"].items[0].members[field] = value;
        return receipts;
    };
    // The same rule for the periods that a begun run has registered, one for each request.
    const auto registered = [&](const Json& proof, const std::vector<Json>& periods, const char* refusal,
                                const std::string& chart = "1") {
        auto receipt = parse_json(R"({"version":1,"periods":[]})");
        receipt.members["periods"].items = periods;
        try {
            require_requested_periods(receipt.dump(), proof.dump(), chart, ends_early);
            assert(!refusal);
        } catch (const std::runtime_error& error) {
            assert(refusal && std::string(error.what()).find(refusal) != std::string::npos);
            ++refusals;
        }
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
             // The chart's own bars come closed, whatever the hours are.
             Period{"75", Json::string("75"), nullptr},
             Period{"15", Json::string("75"), "request.security.timeframe (75: with these trading hours"},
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
        registered(proof, {requested}, refusal, chart);
    }
    // A period that comes from an input passes before the run if the library can tell it once the
    // run has begun. Nothing else that the receipt leaves open passes with it.
    auto [open_base, open_proof] = asking("timeframe", Json::string("higher"));
    auto& unresolved = open_base.members["unresolved"].items;
    unresolved = {Json::string("request.security[0].timeframe")};
    const char* unknown = "request.security.timeframe (a live run has to know the period before it starts: higher)";
    refused(open_base, open_proof, unknown);
    admitted(open_base, open_proof, "1", {}, true);
    for (const auto& entry : {"request.security[0].lookahead", "request.security[unpinned:0]", "timenow"}) {
        unresolved.push_back(Json::string(entry));
        refused(open_base, open_proof, entry, "bars", "1", "1", {}, true);
        unresolved.pop_back();
    }
    // No run registers a period that the script works out on each bar.
    registered(open_proof, {Json{}}, unknown);
    registered(open_proof, {}, "request.security (receipt count disagreement)");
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
    // By the same place, orders on the close are taken on closed bars, on every chart period.
    const std::string on_closed_bars =
        "process_orders_on_close (taken on closed bars only, from a library with the confirmed-bar receipt)";
    for (const auto& period : {"1", "15", "D"})
        admitted(legacy, confirmed, period);
    refused(legacy, Json{}, on_closed_bars);
    refused(legacy, confirmed, on_closed_bars, "ticks");
    refused(legacy, confirmed, on_closed_bars, "bars", "1", "5");
    admitted(legacy, confirmed, "1", {{"process_orders_on_close", "false"}, {"slippage", "1"}});
    legacy.members["declarations"].members["process_orders_on_close"] = Json::boolean(false);
    // An override that asks for them counts like the declaration.
    for (const auto& value : {"true", "1"}) {
        const Overrides overrides{{"process_orders_on_close", value}};
        admitted(legacy, confirmed, "1", overrides);
        refused(legacy, Json{}, on_closed_bars, "bars", "1", "1", overrides);
        refused(legacy, confirmed, on_closed_bars, "ticks", "1", "1", overrides);
    }
    // So does an override that asks for another switch.
    // expectation corrected: use_bar_magnifier refused -> taken, because it works on history only
    // (docs/strategy-capabilities.md, "It takes true magnifier and historical-tick declarations").
    admitted(legacy, confirmed, "1", {{"use_bar_magnifier", "true"}});
    refused(legacy, confirmed, "calc_on_order_fills", "bars", "1", "1", {{"calc_on_order_fills", "true"}});
    // By the same place, a flag that tells history from new bars is taken where only the chart reads
    // it. The library answers it by the run, on ticks too: in a stream barstate.islast is false on
    // every warmup bar and true on every new one (docs/pages/live-surface.md), which
    // test_n_day_chart_timeframe.cpp shows.
    const auto leaves_open = [](Json base, const std::string& entry) {
        base.members["unresolved"].items = {Json::string(entry)};
        return base;
    };
    for (const std::string flag : {"barstate.ishistory", "barstate.isrealtime", "barstate.islast",
                                   "barstate.islastconfirmedhistory"}) {
        const auto on_the_chart = leaves_open(legacy, flag + " (read on the chart only)");
        admitted(on_the_chart, confirmed, "15");
        require_close_only_capabilities(on_the_chart.dump());
        require_close_only_capabilities(on_the_chart.dump(), confirmed.dump(), "ticks", "1", "5");
        admitted(leaves_open(several_base, flag + " (read on the chart only)"), several_proof);
        // A requested bar has no such flag of its own.
        const auto in_a_request = flag + " (read inside a request)";
        refused(leaves_open(legacy, in_a_request), confirmed, in_a_request);
    }
    // An older library's entry doesn't say where the script reads the flag.
    for (const auto& entry : {"barstate.isrealtime (compiled historical-only approximation)",
                              "barstate.islast (stream endpoint is not batch-equivalent)",
                              "barstate.islastconfirmedhistory (stream endpoint is not batch-equivalent)"})
        refused(leaves_open(legacy, entry), confirmed, entry);
    legacy.members["requirements"].members["intrabar_persistence"] = Json::boolean(true);
    confirmed.members["intrabar_persistence"] = Json::boolean(true);
    // By the same place, a bar is worked out once on closed bars, so a varip lives from bar to bar,
    // on every period.
    for (const auto& period : {"1", "5", "15", "D"})
        admitted(legacy, confirmed, period);
    refused(legacy, Json{}, "intrabar_persistence");
    refused(legacy, confirmed, "intrabar_persistence", "ticks");
    refused(legacy, confirmed, "intrabar_persistence", "bars", "1", "5");
    std::cout << "confirmed capability policy: one rule for requests, varip on every period, orders on the close on closed bars, flags read on the chart, refusals=" << refusals << " PASS\n";
}
