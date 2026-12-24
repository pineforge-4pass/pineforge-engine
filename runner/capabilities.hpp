#pragma once

#include "json.hpp"
#include "../src/source/declared_currency.hpp"
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::live {

// The reason tells the user why a live run refuses the switch, or where a run that takes it
// goes without it. One that `needs_trades` is refused only where none come.
struct BooleanPolicy { const char* name; bool refuse_true; const char* reason; bool needs_trades = false; };
inline constexpr BooleanPolicy close_only_boolean_policy[] = {
    {"calc_on_every_tick", true, " (needs the trades inside a bar: --mode ticks)", true},
    {"calc_on_order_fills", true, " (a fill starts no calculation in a live run)"},
    {"process_orders_on_close", true, " (taken on closed bars only, from a library with the confirmed-bar receipt)"},
    {"use_bar_magnifier", false, " (works on history only); the warmup runs without it, so trades in the "
                                 "warmup can differ from a backtest of the same script"},
    {"fill_orders_on_standard_ohlc", false, ""},  // The chart has the market's own bars.
    {"calc_on_every_history_tick", false, " (works on history only); the warmup has it and new bars don't, so trades "
                                          "on new bars can differ from a later backtest over them"},
    {"timeframe_gaps", false, ""},
    {"dynamic_requests", false, ""},
};

inline void require_close_only_boolean(const std::string& name, bool enabled, bool closed_bars, bool trades) {
    if (closed_bars && name == "process_orders_on_close")
        return;
    for (const auto& policy : close_only_boolean_policy)
        if (name == policy.name && enabled && policy.refuse_true && !(policy.needs_trades && trades))
            throw std::runtime_error("close-only stream cannot honour compiled declaration: " +
                                     name + policy.reason);
}

inline std::uint32_t parse_limit_fill_penetration_assumption(std::string_view text) {
    if (text.empty())
        throw std::runtime_error("backtest_fill_limits_assumption must be a non-negative integer");
    for (const char c : text) {
        if (c < '0' || c > '9')
            throw std::runtime_error("backtest_fill_limits_assumption must be a non-negative integer");
    }
    std::uint32_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
        value > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
        throw std::runtime_error("backtest_fill_limits_assumption must be a non-negative integer");
    }
    return value;
}

inline std::uint32_t parse_native_limit_fill_penetration(const Json& execution) {
    const auto* field = execution.find("limit_fill_penetration_ticks");
    if (!field)
        return 0u;
    if (field->kind != Json::Kind::Number)
        throw std::runtime_error(
            "native spec limit_fill_penetration_ticks must be a non-negative integer");
    try {
        return field->integer<std::uint32_t>();
    } catch (const std::exception&) {
        throw std::runtime_error(
            "native spec limit_fill_penetration_ticks must be a non-negative integer");
    }
}

// The length of a period in seconds, a month as the engine's nominal month
// (timeframe.in_seconds). Nothing for a text that names no period.
inline std::optional<std::int64_t> period_seconds(std::string_view period) {
    std::int64_t unit = 60;
    const char letter = period.empty() ? '\0' : period.back();
    if (letter == 'S' || letter == 'D' || letter == 'W' || letter == 'M') {
        unit = letter == 'S' ? 1 : letter == 'D' ? 86400 : letter == 'W' ? 604800 : 2628003;
        period.remove_suffix(1);
        if (period.empty())
            return unit;
    }
    std::int32_t count = 0;
    const auto parsed = std::from_chars(period.data(), period.data() + period.size(), count);
    if (parsed.ec != std::errc{} || parsed.ptr != period.data() + period.size() || count <= 0)
        return std::nullopt;
    return count * unit;
}

[[noreturn]] inline void refuse_declaration(const std::string& name) {
    throw std::runtime_error("close-only stream cannot honour compiled declaration: " + name);
}

inline constexpr const char* only_own_bars = "a live run has the chart's own bars and nothing else)";

// Whether the market's hours let a requested bar of so many seconds end before it has traded: a bar
// that opens in a break ends at an extended close before that break. A run over all bars shows it then.
using EndsBeforeTrading = std::function<bool(std::int64_t)>;

// A requested period has to be the chart's own, which an empty text means too, or a longer one.
// A period without a text goes by the name it has in the script.
inline void require_requested_period(const Json& period, const std::string& name,
                                     const std::string& script_tf, const EndsBeforeTrading& ends_early) {
    const bool told = period.kind == Json::Kind::String;
    if (told && (period.value.empty() || period.value == "timeframe.period"))
        return;
    const auto& text = told ? period.value : name;
    const auto requested = told ? period_seconds(text) : std::nullopt;
    if (!requested)
        refuse_declaration("request.security.timeframe (a live run has to know the period before it starts" +
                           (text.empty() ? ")" : ": " + text + ")"));
    const auto chart = period_seconds(script_tf);
    if (!chart || *requested < *chart)
        refuse_declaration("request.security.timeframe (" + text + " is below the chart's " + script_tf + ": " +
                           only_own_bars);
    if (*requested > *chart && ends_early && ends_early(*requested))
        refuse_declaration("request.security.timeframe (" + text + ": with these trading hours such a bar can "
                           "end before it has traded, and a live run can't know it then)");
}

// The periods that a begun run has registered, one for each request of the confirmed-bar receipt
// and in its order. There is none for a period that the script works out on each bar.
inline void require_requested_periods(const std::string& receipt, const std::string& confirmed_receipt,
                                      const std::string& script_tf, const EndsBeforeTrading& ends_early = {}) {
    const auto document = parse_json(receipt);
    only_fields(document, {"version", "periods"});
    const auto confirmed = parse_json(confirmed_receipt);
    const auto& periods = document.at("periods").items;
    const auto& requests = confirmed.at("requests").items;
    if (periods.size() != requests.size())
        refuse_declaration("request.security (receipt count disagreement)");
    for (std::size_t index = 0; index < periods.size(); ++index)
        require_requested_period(periods[index], requests[index].at("timeframe").value, script_tf, ends_early);
}

// A library that `tells_periods` hands them over once the run has begun: the caller then asks
// require_requested_periods, and here a request's period stays open.
inline void require_close_only_capabilities(const std::string& receipt,
                                            const std::string& confirmed_receipt,
                                            const std::string& mode,
                                            const std::string& input_tf,
                                            const std::string& script_tf,
                                            const std::vector<std::pair<std::string, std::string>>& overrides = {},
                                            bool tells_periods = false,
                                            const EndsBeforeTrading& ends_early = {}) {
    const auto document = parse_json(receipt);
    only_fields(document, {"version", "declarations", "requests", "requirements", "unresolved"});
    const auto refuse = refuse_declaration;
    const bool trades = mode == "ticks";
    Json confirmed;
    bool has_confirmed = !confirmed_receipt.empty();
    if (has_confirmed) {
        confirmed = parse_json(confirmed_receipt);
        const auto& proof_version = confirmed.at("version");
        if (proof_version.kind != Json::Kind::Number)
            refuse("confirmed-bar capabilities version");
        has_confirmed = proof_version.value == "1";
    }
    if (has_confirmed) {
        only_fields(confirmed, {"version", "requests", "orders", "intrabar_persistence"});
        if (confirmed.at("requests").kind != Json::Kind::Array ||
            confirmed.at("intrabar_persistence").kind != Json::Kind::Bool)
            refuse("confirmed-bar capabilities metadata");
    }
    // Each bar comes closed and is worked out once.
    const bool closed_bars = has_confirmed && mode == "bars" && input_tf == script_tf;
    const auto& version = document.at("version");
    if (version.kind != Json::Kind::Number || version.value != "1")
        throw std::runtime_error("capabilities receipt version mismatch");
    const auto& declarations = document.at("declarations");
    only_fields(declarations, {"calc_on_every_tick", "calc_on_order_fills", "process_orders_on_close",
                              "use_bar_magnifier", "fill_orders_on_standard_ohlc",
                              "backtest_fill_limits_assumption", "currency", "timeframe",
                              "timeframe_gaps", "dynamic_requests", "calc_on_every_history_tick"});
    const auto& pooc_declaration = declarations.at("process_orders_on_close");
    if (pooc_declaration.kind != Json::Kind::Bool)
        refuse("process_orders_on_close");
    require_close_only_boolean("process_orders_on_close", pooc_declaration.value == "true", closed_bars, trades);
    const auto& requests = document.at("requests");
    if (requests.kind != Json::Kind::Array)
        refuse("request.security metadata");
    // A live run takes every request.security of the chart's own symbol whose
    // period isn't below the chart's, on closed bars.
    std::size_t request_index = 0;
    for (const auto& request : requests.items) {
        const auto& function = request.at("function");
        const auto name = function.kind == Json::Kind::String ? function.value : "request.*";
        if (!has_confirmed)
            refuse(name + ": the native stream does not yet reproduce the batch for requested series");
        if (name != "request.security")
            refuse(name + " (" + only_own_bars);
        if (request.at("feed").kind != Json::Kind::String || request.at("feed").value != "chart")
            refuse(name + ".feed (" + only_own_bars);
        if (mode != "bars")
            refuse(name + " (taken on closed bars only, not on ticks)");
        if (input_tf != script_tf)
            refuse(name + " (the input period has to be the script's)");
        if (request_index >= confirmed.at("requests").items.size())
            refuse(name + " (receipt count disagreement)");
        const auto& proof = confirmed.at("requests").items[request_index++];
        only_fields(proof, {"function", "symbol", "timeframe", "lookahead", "gaps", "heikinashi", "feed", "expression"});
        for (const auto& field : {"function", "symbol", "timeframe", "lookahead", "gaps", "heikinashi", "feed"}) {
            if (request.at(field).dump() != proof.at(field).dump())
                refuse(name + " (receipt disagreement)");
        }
        if (request.at("lookahead").kind != Json::Kind::String || request.at("lookahead").value != "barmerge.lookahead_off")
            refuse(name + ".lookahead (a live run can't know a period's last price before the period ends)");
        if (!tells_periods)
            require_requested_period(request.at("timeframe"), {}, script_tf, ends_early);
    }
    if (has_confirmed && request_index != confirmed.at("requests").items.size())
        refuse("request.security (receipt count disagreement)");
    const auto& unresolved = document.at("unresolved");
    if (unresolved.kind != Json::Kind::Array)
        refuse("unresolved execution requirements");
    for (const auto& value : unresolved.items) {
        if (value.kind != Json::Kind::String)
            refuse("unresolved execution requirements");
        const auto& entry = value.value;
        const auto reads = [&](const std::string& head, const std::string& tail) {
            return entry.size() > head.size() + tail.size() && entry.rfind(head, 0) == 0 &&
                   entry.compare(entry.size() - tail.size(), tail.size(), tail) == 0;
        };
        // The library answers such a flag by the run. The warmup is history, and another bar
        // follows its last one. Every new bar is realtime and the chart's last one.
        if (reads("barstate.", " (read on the chart only)"))
            continue;
        if (!tells_periods || !reads("request.security[", "].timeframe"))
            refuse(entry + " (unresolved at compilation)");
    }
    for (const auto& policy : close_only_boolean_policy) {
        const auto& value = declarations.at(policy.name);
        if (value.kind != Json::Kind::Bool)
            refuse(policy.name);
        require_close_only_boolean(policy.name, value.value == "true", closed_bars, trades);
    }
    const auto& assumption = declarations.at("backtest_fill_limits_assumption");
    if (assumption.kind != Json::Kind::Number)
        refuse("backtest_fill_limits_assumption (must be a non-negative integer)");
    try {
        (void)parse_limit_fill_penetration_assumption(assumption.value);
    } catch (const std::exception&) {
        refuse("backtest_fill_limits_assumption (must be a non-negative integer)");
    }
    // Which currency it is counts against the symbol's: see require_account_rate.
    if (declarations.at("currency").kind != Json::Kind::String)
        refuse("currency (must be a text)");
    const auto& requirements = document.at("requirements");
    only_fields(requirements, {"auxiliary_security_feeds", "native_security_feeds", "fx_curve",
                              "recorded_series", "historical_probe_overrides", "intrabar_persistence"});
    // True for every currency that the script names, also for the symbol's own.
    if (requirements.at("fx_curve").kind != Json::Kind::Bool)
        refuse("fx_curve");
    for (const auto& name : {"auxiliary_security_feeds", "native_security_feeds",
                             "recorded_series", "historical_probe_overrides", "intrabar_persistence"}) {
        const auto& value = requirements.at(name);
        // On closed bars this value lives from bar to bar.
        if (std::string(name) == "intrabar_persistence" && value.kind == Json::Kind::Bool &&
            value.value == "true" && closed_bars &&
            confirmed.at("intrabar_persistence").value == "true")
            continue;
        if (value.kind != Json::Kind::Bool || value.value != "false")
            refuse(name);
    }
    for (const auto& [name, value] : overrides)
        require_close_only_boolean(name, value == "true" || value == "1", closed_bars, trades);
}

inline void require_close_only_capabilities(const std::string& receipt) {
    require_close_only_capabilities(receipt, {}, "unproven", {}, {});
}

inline bool declares_switch(const std::string& receipt, const std::string& name) {
    return parse_json(receipt).at("declarations").at(name).value == "true";
}

// The switches that the script turns on and that new bars go without, each with the reason.
inline std::vector<std::string> idle_switches(const std::string& receipt) {
    std::vector<std::string> found;
    for (const auto& policy : close_only_boolean_policy)
        if (!policy.refuse_true && *policy.reason && declares_switch(receipt, policy.name))
            found.push_back(std::string(policy.name) + policy.reason);
    return found;
}

// A script's account in another currency than the symbol's needs a rate between the two.
inline void require_account_rate(const std::string& receipt, const std::string& symbol_currency,
                                 bool has_rate) {
    const auto declared = parse_json(receipt).at("declarations").at("currency").value;
    if (has_rate || source::detail::account_uses_quote(declared, symbol_currency))
        return;
    throw std::runtime_error("close-only stream cannot honour compiled declaration: currency (the account is in " +
                             std::string(source::detail::declared_currency(declared)) + " and the symbol in " +
                             symbol_currency + ", and the run has no rate between them; "
                             "--syminfo currency=CODE names the symbol's currency, and "
                             "--syminfo currency_rates=JSON gives the rates to a run on closed bars)");
}

// The settings receipt lists every override that the library's own setter takes.
inline bool lists_override(const std::string& settings_receipt, const std::string& name) {
    if (settings_receipt.empty())
        return false;
    const auto document = parse_json(settings_receipt);
    if (const auto* overrides = document.find("overrides"))
        for (const auto& row : overrides->items)
            if (const auto* listed = row.find("name"); listed && listed->value == name)
                return true;
    return false;
}

// How far a price has to pass a limit order, from a library that can't say how far.
inline void require_fill_limits(const std::string& settings_receipt,
                                const std::vector<std::pair<std::string, std::string>>& overrides) {
    const std::string name = "backtest_fill_limits_assumption";
    bool known = lists_override(settings_receipt, name);
    for (const auto& [key, value] : overrides)
        known = known || key == name;
    if (!known)
        throw std::runtime_error("compiled strategy cannot report " + name + ", the ticks that a price has to "
                                 "pass a limit order by; compile it again with this version, or give the number: "
                                 "--override " + name + "=N");
}

}
