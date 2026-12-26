// SPDX-License-Identifier: Apache-2.0
#include "native_startup.hpp"
#include "transport.hpp"

#include <pineforge/native_calendar.hpp>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pineforge::live;

namespace {
int failures = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << " " << #cond     \
                      << '\n';                                                      \
            ++failures;                                                             \
        }                                                                           \
    } while (0)

bool throws_containing(const std::function<void()>& fn, const char* needle) {
    try {
        fn();
        return false;
    } catch (const std::exception& e) {
        return std::string(e.what()).find(needle) != std::string::npos;
    }
}

NativeConfigValues complete_native() {
    NativeConfigValues n;
    n.present = true;
    n.session_key = "live-1";
    n.run_number = 1;
    n.input_tf = "5";
    n.script_tf = "10";
    n.timezone = "UTC";
    n.session = "24x7";
    n.chart_timezone = "";
    n.ticker = "MOCK";
    n.tickerid = "TEST:MOCK";
    n.type = "crypto";
    n.currency = "USDT";
    n.basecurrency = "ETH";
    n.description = "";
    n.volumetype = "";
    n.initial_capital = 10000;
    n.point_value = 1;
    n.account_fx = 1;
    n.price_tick = 0.01;
    n.fee_kind = 2;
    n.fee_value = 6;
    n.allowed_open_directions = 3;
    return n;
}

std::string native_json(const NativeConfigValues& n) {
    auto opt = [](bool present, const std::string& value) {
        return present ? value : "null";
    };
    return std::string("{\"run\":{\"session_key\":\"") + n.session_key +
           "\",\"run_number\":" + std::to_string(n.run_number) +
           "},\"clock\":{\"input_tf\":\"" + n.input_tf + "\",\"script_tf\":\"" + n.script_tf +
           "\",\"timezone\":\"" + n.timezone + "\",\"session\":\"" + n.session +
           "\",\"chart_timezone\":\"" + n.chart_timezone +
           "\"},\"instrument\":{\"ticker\":\"" + n.ticker + "\",\"tickerid\":\"" + n.tickerid +
           "\",\"type\":\"" + n.type + "\",\"currency\":\"" + n.currency +
           "\",\"basecurrency\":\"" + n.basecurrency + "\",\"description\":\"" + n.description +
           "\",\"volumetype\":\"" + n.volumetype +
           "\"},\"execution\":{\"initial_capital\":10000,\"point_value\":1,\"account_fx\":1,"
           "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"CashPerExecution\","
           "\"fee_value\":6,\"quantity_grid\":" +
           opt(n.optional_mask & 1u, "1") + ",\"close_execution\":\"NextEligiblePoint\","
           "\"max_abs_units\":" +
           opt(n.optional_mask & 2u, "10") + ",\"max_open_lots\":" +
           opt(n.optional_mask & 8u, "4") +
           ",\"allowed_open_directions\":3,\"initial_margin_fraction\":" +
           opt(n.optional_mask & 4u, "0.5") + "}}";
}

pf_bar_t bar(std::int64_t ts) {
    pf_bar_t b{};
    b.timestamp = ts;
    b.open = 100;
    b.high = 102;
    b.low = 99;
    b.close = 101;
    b.volume = 4;
    return b;
}

void legacy_identity_golden() {
    LegacyIdentityFields fields;
    fields.mode = "bars";
    fields.input_tf = "1";
    fields.script_tf = "3";
    fields.session = "24x7";
    fields.timezone = "UTC";
    fields.chart_timezone = "UTC";
    fields.symbol = "TEST:MOCK";
    fields.name = "strategy";
    fields.webhook = "https://receiver.example/order-actions";
    const std::string warmup =
        "timestamp,open,high,low,close,volume\n0,100,102,99,101,4\n";
    const std::string library = "legacy-library-bytes";
    const auto dump = identity_document(fields, warmup, library);
    const std::string expected =
        std::string("{\"chart_timezone\":\"UTC\",\"input_tf\":\"1\",\"inputs\":[],\"library\":\"") +
        sha256_hex(library) + "\",\"mode\":\"bars\",\"name\":\"strategy\",\"overrides\":[],\"parser\":\"" +
        sha256_hex("") + "\",\"parser_config\":\"" + sha256_hex("{}") +
        "\",\"schema\":\"pineforge-native-ledger/v1\",\"script_tf\":\"3\",\"session\":\"24x7\","
        "\"symbol\":\"TEST:MOCK\",\"syminfo\":{},\"timezone\":\"UTC\",\"warmup\":\"" +
        sha256_hex(warmup) + "\",\"webhook\":\"https://receiver.example/order-actions\"}";
    CHECK(dump == expected);
    CHECK(dump.find("pineforge-native-run/v1") == std::string::npos);
    CHECK(dump.find("timezone_dependency") == std::string::npos);
    CHECK(identity(fields, warmup, library) == sha256_hex(expected));
}

void parse_refusals() {
    CHECK(throws_containing([] { parse_native_config("{"); }, "JSON"));
    CHECK(throws_containing(
        [] {
            parse_native_config(
                "{\"run\":{},\"clock\":{},\"instrument\":{},\"execution\":{},\"x\":1}");
        },
        "unknown field"));
    auto n = complete_native();
    auto text = native_json(n);
    auto parsed = parse_native_config(text);
    CHECK(parsed.session_key == "live-1");
    CHECK(parsed.chart_timezone.empty());
    CHECK(parsed.optional_mask == 0);
    CHECK(throws_containing(
        [] { parse_native_config("{\"run\":{\"session_key\":\"a\",\"run_number\":1},\"clock\":{"
                                 "\"input_tf\":\"1\",\"script_tf\":\"1\",\"timezone\":\"UTC\","
                                 "\"session\":\"24x7\",\"chart_timezone\":\"\"},\"instrument\":{"
                                 "\"ticker\":\"t\",\"tickerid\":\"id\",\"type\":\"\",\"currency\":\"\","
                                 "\"basecurrency\":\"\",\"description\":\"\",\"volumetype\":\"\"},"
                                 "\"execution\":{\"initial_capital\":1,\"point_value\":1,"
                                 "\"account_fx\":1,\"price_tick\":1,\"slippage_ticks\":0,"
                                 "\"fee_kind\":\"Nope\",\"fee_value\":0,\"quantity_grid\":null,"
                                 "\"close_execution\":\"NextEligiblePoint\",\"max_abs_units\":null,"
                                 "\"max_open_lots\":null,\"allowed_open_directions\":3,"
                                 "\"initial_margin_fraction\":null}}"); },
        "fee_kind"));
    // expectation corrected: refused -> taken, because "a live run starts
    // wherever a run over history starts" (runner/README.md, "Warmup and feeds").
    for (const char* months : {"M", "3M"}) {
        n.input_tf = n.script_tf = months;
        CHECK(!throws_containing([&] { validate_native_config(n); }, ""));
    }
    n = complete_native();
    n.session_key.clear();
    CHECK(throws_containing([&] { validate_native_config(n); }, "empty required"));
    n = complete_native();
    n.timezone = "No/Such_PineForge_Zone";
    CHECK(throws_containing([&] { validate_native_config(n); }, "timezone"));
}

void explicit_cli() {
    auto n = complete_native();
    NativeClockBindings clock;
    clock.input_tf = "1";
    clock.script_tf = "";
    clock.timezone = "UTC";
    clock.session = "24x7";
    clock.chart_timezone = "UTC";
    clock.symbol = "";
    apply_native_config(clock, n);
    CHECK(clock.input_tf == "5");
    CHECK(clock.script_tf == "10");
    CHECK(clock.symbol == "TEST:MOCK");
    CHECK(clock.chart_timezone.empty());
    clock = {};
    clock.input_tf = "1";
    clock.explicit_flags.insert("--input-tf");
    CHECK(throws_containing([&] { apply_native_config(clock, n); }, "contradicts"));
}

void native_history_gaps() {
    auto n = complete_native();
    validate_native_config(n);
    std::vector<pf_bar_t> ok{bar(0), bar(300000), bar(600000), bar(900000)};
    require_native_warmup(n, ok);
    std::vector<pf_bar_t> missing{bar(0), bar(300000), bar(900000)};
    CHECK(throws_containing([&] { require_native_warmup(n, missing); }, "in-session gap"));
    std::vector<pf_bar_t> mid{bar(0), bar(150000)};
    CHECK(throws_containing([&] { require_native_warmup(n, mid); }, "aligned"));
    const auto csv = history("timestamp,open,high,low,close,volume\n"
                             "0,100,102,99,101,4\n300000,100,102,99,101,4\n");
    CHECK(csv.size() == 2);
}

void daily_dst_continuity() {
    auto n = complete_native();
    n.input_tf = "D";
    n.script_tf = "D";
    n.timezone = "America/New_York";
    n.session = "24x7";
    validate_native_config(n);
    constexpr std::int64_t mar8 = 1741410000000;
    constexpr std::int64_t mar9 = 1741496400000;
    constexpr std::int64_t mar10 = 1741579200000;
    require_native_warmup(n, std::vector<pf_bar_t>{bar(mar8), bar(mar9), bar(mar10)});
    CHECK(throws_containing(
        [&] {
            require_native_warmup(n, std::vector<pf_bar_t>{bar(mar8), bar(mar10)});
        },
        "in-session gap"));
    n.input_tf = "W";
    n.script_tf = "W";
    n.timezone = "UTC";
    n.session = "24x7";
    validate_native_config(n);
    constexpr std::int64_t week0 = 1736121600000;  // Monday 2025-01-06 00:00 UTC
    constexpr std::int64_t week1 = 1736726400000;  // Monday 2025-01-13 00:00 UTC
    constexpr std::int64_t week3 = 1737331200000;  // Monday 2025-01-20 00:00 UTC
    require_native_warmup(n, std::vector<pf_bar_t>{bar(week0), bar(week1)});
    CHECK(throws_containing(
        [&] {
            require_native_warmup(n, std::vector<pf_bar_t>{bar(week0), bar(week3)});
        },
        "in-session gap"));
}

void timezone_identity() {
    auto utc = timezone_rule_identity("UTC", true);
    CHECK(utc.kind == Json::Kind::Object);
    CHECK(utc.at("kind_name").text() == "utc");
    CHECK(utc.at("effective_definition").text() == "UTC");
    CHECK(utc.dump().find("unavailable:") == std::string::npos);
    auto offset = timezone_rule_identity("UTC+5", true);
    CHECK(offset.at("kind_name").text() == "fixed-offset");
    auto posix = timezone_rule_identity("EST5EDT,M3.2.0,M11.1.0", true);
    CHECK(posix.at("kind_name").text() == "posix-explicit");
    CHECK(posix.at("effective_definition").text() == "EST5EDT,M3.2.0,M11.1.0");
    CHECK(posix.at("resources").items.empty());
    CHECK(posix.dump().find("unavailable:") == std::string::npos);
    auto empty = timezone_rule_identity("", false);
    CHECK(empty.kind == Json::Kind::Null);
    CHECK(throws_containing([] { timezone_rule_identity("", true); }, "timezone"));
    auto ny = timezone_rule_identity("America/New_York", true);
    CHECK(ny.at("kind_name").text() == "tzfile");
    CHECK(ny.at("resources").items.size() == 1);
    CHECK(ny.at("resources").items[0].at("sha256").text().size() == 64);
    CHECK(ny.dump().find("unavailable:") == std::string::npos);
}

void native_identity_changes() {
    auto n = complete_native();
    validate_native_config(n);
    const std::string warmup = "timestamp,open,high,low,close,volume\n0,100,102,99,101,4\n";
    const std::string library = "lib-a";
    const auto base = native_identity(n, "bars", "strategy", "http://example/hook", warmup, library);
    auto other = n;
    other.run_number = 2;
    CHECK(native_identity(other, "bars", "strategy", "http://example/hook", warmup, library) != base);
    other = n;
    other.session_key = "live-2";
    CHECK(native_identity(other, "bars", "strategy", "http://example/hook", warmup, library) != base);
    CHECK(native_identity(n, "ticks", "strategy", "http://example/hook", warmup, library) != base);
    CHECK(native_identity(n, "bars", "strategy", "http://example/hook", warmup, "lib-b") != base);
    CHECK(native_identity(n, "bars", "strategy", "http://example/hook", warmup + "x", library) != base);
    other = n;
    other.timezone = "UTC+5";
    validate_native_config(other);
    CHECK(native_identity(other, "bars", "strategy", "http://example/hook", warmup, library) != base);
    other = n;
    other.timezone = "America/New_York";
    validate_native_config(other);
    CHECK(native_identity(other, "bars", "strategy", "http://example/hook", warmup, library) != base);
    other = n;
    other.chart_timezone = "UTC";
    validate_native_config(other);
    CHECK(native_identity(other, "bars", "strategy", "http://example/hook", warmup, library) != base);
    const auto dump = native_identity_document(n, "bars", "strategy", "http://example/hook",
                                               warmup, library);
    CHECK(dump.find("pineforge-native-run/v1") != std::string::npos);
    CHECK(dump.find("unavailable:") == std::string::npos);
    CHECK(dump.find("\"chart_timezone\":\"\"") != std::string::npos);
    CHECK(dump.find("\"chart_timezone_dependency\":null") != std::string::npos);
}

// The setting of a feed that sends closing prints. A file without it, or with false, reads and is
// named as before: its ledger goes on.
void closing_prints_setting() {
    const auto with = [](const char* value) {
        auto text = native_json(complete_native());
        return text.insert(text.size() - 2, std::string(",\"closing_prints\":") + value);
    };
    const auto named = [](const NativeConfigValues& n) {
        return native_identity_document(n, "bars", "strategy", "", "warmup", "library");
    };
    const auto without = parse_native_config(native_json(complete_native()));
    const auto no = parse_native_config(with("false"));
    const auto yes = parse_native_config(with("true"));
    CHECK(!native_run_spec(without).closing_prints);
    CHECK(!native_run_spec(no).closing_prints);
    CHECK(native_run_spec(yes).closing_prints);
    CHECK(named(without).find("closing_prints") == std::string::npos);
    CHECK(named(no) == named(without));
    CHECK(named(yes) != named(without));
    // The word for a feed that sends one in front of each break inside the trading day as well.
    const auto all = parse_native_config(with("\"all\""));
    CHECK(!native_run_spec(yes).prints_at_breaks);
    CHECK(native_run_spec(all).closing_prints);
    CHECK(native_run_spec(all).prints_at_breaks);
    CHECK(named(all) != named(yes));
    // The word for a feed that sends none there. The run is that of true, and its ledger is, too.
    const auto last = parse_native_config(with("\"last\""));
    CHECK(native_run_spec(last).closing_prints);
    CHECK(!native_run_spec(last).prints_at_breaks);
    CHECK(named(last) == named(yes));
    // The numbers that the facts of a script's symbol have for the three.
    CHECK(named(parse_native_config(with("0"))) == named(no));
    CHECK(named(parse_native_config(with("1"))) == named(yes));
    CHECK(named(parse_native_config(with("2"))) == named(all));
    // expectation corrected: "true or false" -> with the word "all", because the file has it now, and 1 is taken
    // instead of refused, because a user can write the word or its number in every place (runner/README.md).
    // expectation corrected: with the word "last", because the file has it now (the same page).
    for (const char* wrong : {"3", "null", "\"true\""})
        CHECK(throws_containing([&] { parse_native_config(with(wrong)); },
                                "closing_prints must be true, false, \"last\" or \"all\""));
}

constexpr std::int64_t kDayMs = 86400000;

// 00:00 UTC of a civil date, in Unix milliseconds.
std::int64_t utc(int year, int month, int day) {
    return pineforge::native_calendar::native_civil_days(year, month, day) * kDayMs;
}

void warmup_refusal_reasons() {
    auto n = complete_native();
    n.input_tf = "15";
    n.script_tf = "15";
    n.timezone = "America/New_York";
    n.session = "0930-1600:23456";
    validate_native_config(n);

    // Friday 7 March 2025 and the following Saturday are both at UTC-5.
    const auto friday = utc(2025, 3, 7) + 5 * 3600000;
    const auto at = [friday](int hour, int minute) {
        return friday + (hour * 60 + minute) * 60000;
    };
    const auto reason = [&](std::int64_t first, std::int64_t next, bool advises = false) -> std::string {
        try {
            require_native_warmup(n, {bar(first), bar(next)}, advises);
            return {};
        } catch (const std::runtime_error& e) {
            return e.what();
        }
    };
    const auto closed = [](std::int64_t timestamp) {
        return "native warmup bar is not aligned to the configured calendar; warmup must contain chart bars "
               "at the input timeframe, labelled at session-aware opening times. The market is closed at timestamp " +
               std::to_string(timestamp) + ". A ledger begun with such a bar cannot go on: begin a new one";
    };

    // expectation corrected: the text as before -> with the setting for such a feed behind it, because
    // a bar at the close itself is refused by naming it (runner/README.md, "Pine strategies use
    // chart-timeframe input"). The setting has a word for each kind of such a feed (the same page).
    // expectation corrected: true -> "last", because that word is an answer on hours with a break, too (the same page).
    // expectation corrected: "If the feed sends closing prints" -> "... the closing auction's price as a row of its own",
    // behind the hours of that date, because its trading can have gone on, and then the setting makes orders late
    // ("If the market trades longer on a single day", docs/pages/streaming.md).
    const std::string longer = ". If the market trades longer on 2025-03-07, give the run that day's hours: "
                               "[20250307,\"0930-<close>\"] in the native config's session_corrections";
    const std::string print = ". If the feed sends the closing auction's price as a row of its own, set closing_prints "
                              "in the native config, \"last\" for one at the last close of each trading day, \"all\" if "
                              "it sends one in front of each break inside that day as well, such as noon or the end of "
                              "a night";
    CHECK(reason(at(15, 45), at(16, 0)) == closed(at(16, 0)) + longer + print);
    // expectation corrected: no advice -> the hours of that date, for the same reason.
    CHECK(reason(at(15, 0), at(18, 0)) == closed(at(18, 0)) + longer);
    const auto gap = [](const char* missing, const std::string& advice) {
        // expectation corrected: "add a day off to the run's session_holidays" -> the date in session_corrections,
        // because its entries join a market profile's, and a list of one's own replaces the whole of its days off.
        return std::string("native warmup has an in-session gap: the first missing bar opens at ") + missing +
               " (America/New_York). If the market was closed, name the date in the run's session_corrections, beside "
               "all other days off and short days, also those of the same year ahead of your first bar, such as "
               "1 January: a day off as 20250307=DAYOFF, a short day with its hours." + advice;
    };
    // expectation corrected: the first clause alone -> the whole text, because the refusal
    // of a warmup names the first missing bar as the one of a live bar does.
    CHECK(reason(at(15, 0), at(15, 30)) == gap("2025-03-07 15:15", ""));
    const auto saturday = at(9, 30) + kDayMs;
    CHECK(reason(at(15, 45), saturday) == closed(saturday));
    // Such a refusal can also say how to run a chart that has early and late bars (runner/README.md, "Warmup and
    // feeds"). The bar at the close can be the first late one. That of a Saturday is neither.
    const std::string whole_day = ". If the chart has early and late bars, give the run its whole day: all of its "
                                  "hours in --session, the regular ones in --syminfo regular_hours, and --syminfo "
                                  "session_kind=extended. For a share in New York --market-profile "
                                  "us-shares-extended has them";
    CHECK(reason(at(15, 45) - kDayMs, at(8, 0), true) == closed(at(8, 0)) + whole_day);
    CHECK(reason(at(15, 0), at(18, 0), true) == closed(at(18, 0)) + longer + whole_day);
    CHECK(reason(at(15, 45), at(16, 0), true) == closed(at(16, 0)) + longer + print + whole_day);
    CHECK(reason(at(15, 45), saturday, true) == closed(saturday));

    // A correction excuses missing bars but does not reject a consecutive bar.
    n.session_corrections.emplace_back(20250307, "0930-1300");
    CHECK(reason(at(12, 45), at(13, 0)).empty());
    // With the short day in the session itself, 13:00 is outside trading hours.
    n.session_corrections.clear();
    n.session = "0930-1600:23456#20250307/0930-1300:23456#20250308/0930-1600:23456";
    // expectation corrected: as above, with the setting behind it, and now with the hours of that date ahead of it.
    CHECK(reason(at(12, 45), at(13, 0)) == closed(at(13, 0)) + longer + print);

    // A feed that says so has them in its history, too. A bar can still be missing before one.
    n.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS;
    CHECK(reason(at(12, 45), at(13, 0)).empty());
    CHECK(reason(at(12, 30), at(13, 0)) == gap("2025-03-07 12:45", ""));
    // expectation corrected: no advice -> the hours of that date, as above.
    CHECK(reason(at(12, 45), at(13, 15)) == closed(at(13, 15)) + longer);
    n.optional_mask = complete_native().optional_mask;

    // The hours end within the bar of 13:45, and Monday, at UTC-4, opens behind it.
    n.session = "0845-1346:23456";
    const auto monday = at(8, 45) + 3 * kDayMs - 3600000;
    CHECK(reason(at(13, 30), monday) == gap("2025-03-07 13:45", " The hours 0845-1346 end 1 minute into the "
        "missing bar. If trading ends at 13:45, write this window as 0845-1345E0845-1346."));
    n.session = "0845-1345E0845-1346:23456";
    CHECK(reason(at(13, 30), monday).empty());

    // These hours put Monday's night on Friday's evening, and the market trades it on Sunday's. Its bars follow
    // Friday's last one, and one that is missing there is named as on Monday's evening. A C++ program and a script
    // have it alike.
    n.timezone = "America/Chicago";
    n.session = "1900-0745,0830-1320:23456";
    const auto local = [](int day, int hour, int minute) {  // of January 2025, at UTC-6
        return utc(2025, 1, day) + ((hour + 6) * 60 + minute) * 60000;
    };
    const auto lacks = [](const std::string& text, const char* missing) {
        return text.rfind(std::string("native warmup has an in-session gap: the first missing bar opens at ") + missing
                          + " (America/Chicago). If the market was closed, ", 0) == 0;
    };
    for (const bool native : {true, false}) {
        n.present = native;
        CHECK(reason(local(10, 13, 15), local(12, 19, 0)).empty());
        CHECK(lacks(reason(local(12, 19, 0), local(12, 19, 30)), "2025-01-12 19:15"));
        CHECK(lacks(reason(local(12, 21, 45), local(13, 8, 30)), "2025-01-12 22:00"));
        CHECK(lacks(reason(local(13, 21, 45), local(14, 8, 30)), "2025-01-13 22:00"));
    }
}

// A bar beside the openings of the hours' bars: the refusal names it and where bars open there. "For a Hong Kong share
// write `0930-1200A0900U1300-1600`" (docs/pages/upgrading-2.0.md): TradingView counts its bars of an hour from the full
// hour. If every bar of the history opens so, the refusal has these hours, and with them the history is taken. "A closing
// print has to fit the feed's own bars" (docs/pages/streaming.md), and the refusal of one says so. The dates are made up.
void a_warmup_beside_the_grid() {
    auto n = complete_native();
    n.input_tf = n.script_tf = "60";
    const auto refusal = [&](const std::string& session, const std::vector<int>& opens) -> std::string {
        n.session = session;
        std::vector<pf_bar_t> bars;
        for (const int hhmm : opens)
            bars.push_back(bar(utc(2035, 2, 5) + (hhmm / 100 * 60 + hhmm % 100) * std::int64_t{60000}));
        try {
            require_native_warmup(n, bars);
            return {};
        } catch (const std::runtime_error& e) {
            return e.what();
        }
    };
    const auto beside = [](const std::string& at, const std::string& before, const std::string& behind) {
        return "native warmup bar is not aligned to the configured calendar; warmup must contain chart bars at the input "
               "timeframe, labelled at session-aware opening times: it opens at 2035-02-" + at +
               " (UTC), and by the run's hours the bars around it open at 2035-02-" + before + " (UTC) and at 2035-02-" +
               behind + " (UTC)";
    };
    const std::string unfit = ". A closing print has to fit the feed's own bars: leave it out, ";
    for (const bool native : {true, false}) {
        n.present = native;
        const auto hours = [](const std::string& text) {
            return ". Every bar of this history fits the hours " + text +
                   ", which count their bars from the full hour: give the run these";
        };
        const std::vector<int> full{930, 1000, 1100, 1300, 1400, 1500};
        CHECK(refusal("0930-1200,1300-1600", full) == beside("05 10:00", "05 09:30", "05 10:30")
              + hours("0930-1200A0900U1300-1600"));
        CHECK(refusal("0930-1200A0900U1300-1600", full).empty());
        CHECK(refusal("0915-1530:23456", {915, 1000, 1100}) == beside("05 10:00", "05 09:15", "05 10:15")
              + hours("0915-1530A0900:23456"));
        // One bar opens at neither grid, or it lies outside the hours: a chart with early and late bars.
        CHECK(refusal("0930-1200,1300-1600", {930, 1000, 1110}) == beside("05 10:00", "05 09:30", "05 10:30"));
        CHECK(refusal("0930-1600", {1000, 1100, 1200, 1300, 1400, 1500, 1600, 1700})
              == beside("05 10:00", "05 09:30", "05 10:30"));
        // A night beside the day keeps the way in which its hours are written.
        CHECK(refusal("0845-1345,1500-0500", {845, 900, 1000}) == beside("05 09:00", "05 08:45", "05 09:45"));
        // The print at a close within the last bar.
        CHECK(refusal("0930-1600", {1430, 1530, 1600}) == beside("05 16:00", "05 15:30", "06 09:30") + unfit
              + "or send shorter bars");
        n.optional_mask |= PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS;
        CHECK(refusal("0930-1600", {1430, 1530, 1600}) == beside("05 16:00", "05 15:30", "06 09:30") + unfit
              + "and the setting closing_prints as well, or send shorter bars");
        n.optional_mask = complete_native().optional_mask;
    }
}

// True when startup admits the chart; the refusal is printed when it does not.
bool admits(const std::function<void()>& startup) {
    try {
        startup();
        return true;
    } catch (const std::exception& e) {
        std::cerr << "refused: " << e.what() << '\n';
        return false;
    }
}

// The bars of a warmup are those that a run over history takes.
void warmup_takes_what_history_takes() {
    auto n = complete_native();
    validate_native_config(n);
    const std::string header = "timestamp,open,high,low,close,volume\n";
    // A market without volume: an empty cell, NaN or no such column. For the
    // file of another symbol docker/README.md says "an empty volume is a symbol
    // that publishes none".
    for (const auto& text : {header + "0,100,102,99,101,\n300000,100,102,99,101, \r\n",
                             header + "0,100,102,99,101,NaN\n300000,100,102,99,101,nan",
                             std::string("timestamp,open,high,low,close\n0,100,102,99,101\n"
                                         "300000,100,102,99,101\n")}) {
        CHECK(admits([&] {
            const auto bars = history(text);
            require_native_warmup(n, bars);
            CHECK(bars.size() == 2);
            for (const auto& one : bars)
                CHECK(one.close == 101 && std::isnan(one.volume));
        }));
    }
    // Prices at zero and below (docs/pages/streaming.md: scripts "accept zero
    // and negative prices in warmup, confirmed bars and ticks").
    CHECK(admits([&] {
        const auto bars = history(header + "0,0,0,0,0,4\n300000,1,2,-3,-2.5,4\n");
        require_native_warmup(n, bars);
        CHECK(bars.size() == 2 && bars[0].low == 0 && bars[1].low == -3 && bars[1].close == -2.5);
    }));
    // A bar before 1970 has a time below zero.
    CHECK(admits([&] {
        const auto bars = history(header + "-300000,100,102,99,101,4\n0,100,102,99,101,4\n");
        require_native_warmup(n, bars);
        CHECK(bars.size() == 2 && bars[0].timestamp == -300000);
    }));
    // A volume below zero, a cell that is no number, a cell too few, a high
    // under the close, a low over the open, and a price that is no number.
    for (const auto* row : {"0,100,102,99,101,-1\n", "0,100,102,99,101,x\n", "0,100,102,99,101\n",
                            "0,100,100,99,101,4\n", "0,100,102,101,101,4\n", "0,NaN,102,99,101,4\n"})
        CHECK(throws_containing([&] { history(header + row); }, ""));
}

// The bars of one chart open at these clock times of its market.
struct Chart {
    const char* timeframe;
    const char* timezone;
    const char* session;
    std::vector<const char*> opens;
    bool script = false;  // the chart of a script, without a native configuration
};

// With a native configuration, or with the labels of a feed.
void start(const Chart& chart, bool native = true) {
    auto n = complete_native();
    n.present = native && !chart.script;
    n.input_tf = n.script_tf = chart.timeframe;
    n.timezone = chart.timezone;
    n.session = chart.session;
    validate_native_config(n);
    std::vector<pf_bar_t> bars;
    for (const auto* open : chart.opens) {
        int year = 0, month = 0, day = 0, hour = 0, minute = 0;
        std::sscanf(open, "%d-%d-%d %d:%d", &year, &month, &day, &hour, &minute);
        const auto found =
            pineforge::native_calendar::resolve_civil(chart.timezone, year, month, day, hour, minute);
        if (!found)
            throw std::runtime_error(std::string("NOT COMPARED: no such time ") + open);
        bars.push_back(bar(found->epoch_ms));
    }
    require_native_warmup(n, bars);
}

// The calendar says where each bar begins, for every period, count and market,
// and a warmup of such bars starts a live run. The openings come from
// include/pineforge/native_calendar.hpp: bars of minutes "add elapsed UTC
// seconds/minutes from the session-day origin". On a script's chart "every comma
// starts a new grid". With a native configuration a comma joins "a window to the
// grid before it", and "S stops the count: a bar that the break cuts goes on
// behind it". Several days "restart on January 1", and a bar is named
// by the "first in-session instant of this interval". Weeks count from "Monday
// 1969-12-29", and on a script's chart "in each year from its first Monday"
// (include/pineforge/native_run_spec.hpp).
void warmup_opens_where_the_calendar_does() {
    std::vector<Chart> charts{
        // The clock goes from 02:00 to 03:00 on 9 March 2025, so 4 hours after
        // midnight it says 05:00. The day's last bar is cut at midnight.
        {"240", "America/New_York", "24x7",
         {"2025-03-08 20:00", "2025-03-09 00:00", "2025-03-09 05:00", "2025-03-09 09:00", "2025-03-09 13:00",
          "2025-03-09 17:00", "2025-03-09 21:00", "2025-03-10 00:00", "2025-03-10 04:00"}},
        {"120", "America/New_York", "24x7",
         {"2025-03-09 00:00", "2025-03-09 03:00", "2025-03-09 05:00", "2025-03-09 07:00", "2025-03-09 09:00",
          "2025-03-09 11:00", "2025-03-09 13:00", "2025-03-09 15:00", "2025-03-09 17:00", "2025-03-09 19:00",
          "2025-03-09 21:00", "2025-03-09 23:00", "2025-03-10 00:00"}},
        {"45", "America/New_York", "24x7",
         {"2025-03-09 00:00", "2025-03-09 00:45", "2025-03-09 01:30", "2025-03-09 03:15", "2025-03-09 04:00"}},
        // It goes back from 02:00 to 01:00 on 2 November: 4 hours after
        // midnight it says 03:00, and the 25th hour is a bar of its own.
        {"240", "America/New_York", "24x7",
         {"2025-11-01 20:00", "2025-11-02 00:00", "2025-11-02 03:00", "2025-11-02 07:00", "2025-11-02 11:00",
          "2025-11-02 15:00", "2025-11-02 19:00", "2025-11-02 23:00", "2025-11-03 00:00", "2025-11-03 04:00"}},
        // Hours that open behind the change count from their own opening.
        {"240", "America/New_York", "1700-1700:23456",
         {"2025-03-07 13:00", "2025-03-09 17:00", "2025-03-09 21:00", "2025-03-10 01:00"}},
        {"240", "America/New_York", "0930-1600:23456",
         {"2025-03-07 09:30", "2025-03-07 13:30", "2025-03-10 09:30", "2025-03-10 13:30"}},
        // A clock that goes forward by half an hour, from 02:00 to 02:30.
        {"60", "Australia/Lord_Howe", "24x7",
         {"2025-10-05 00:00", "2025-10-05 01:00", "2025-10-05 02:30", "2025-10-05 03:30"}},
        {"60", "Australia/Lord_Howe", "24x7",
         {"2025-10-05 22:30", "2025-10-05 23:30", "2025-10-06 00:00", "2025-10-06 01:00"}},
        // A break at noon. On a script's chart the count starts again behind it.
        {"60", "UTC", "0930-1130,1300-1500:23456",
         {"2025-01-06 09:30", "2025-01-06 10:30", "2025-01-06 13:00", "2025-01-06 14:00", "2025-01-07 09:30"}, true},
        {"45", "Asia/Tokyo", "0900-1130,1230-1500:23456",
         {"2025-01-06 09:00", "2025-01-06 09:45", "2025-01-06 10:30", "2025-01-06 11:15", "2025-01-06 12:30",
          "2025-01-06 13:15", "2025-01-06 14:00", "2025-01-06 14:45", "2025-01-07 09:00"}, true},
        {"120", "Asia/Tokyo", "0900-1130,1230-1500:23456",
         {"2025-01-06 09:00", "2025-01-06 11:00", "2025-01-06 12:30", "2025-01-06 14:30", "2025-01-07 09:00"}, true},
        {"60", "Asia/Hong_Kong", "0930-1200,1300-1600:23456",
         {"2025-01-06 09:30", "2025-01-06 10:30", "2025-01-06 11:30", "2025-01-06 13:00", "2025-01-06 14:00",
          "2025-01-06 15:00", "2025-01-07 09:30"}, true},
        // With a native configuration it goes on over the break: a bar opens at 12:00 and has its
        // first trade at 12:30. With an S it stands still there, and the bar of 11:15 lasts until 13:00.
        {"45", "Asia/Tokyo", "0900-1130,1230-1500:23456",
         {"2025-01-06 09:00", "2025-01-06 09:45", "2025-01-06 10:30", "2025-01-06 11:15", "2025-01-06 12:30",
          "2025-01-06 12:45", "2025-01-06 13:30", "2025-01-06 14:15", "2025-01-07 09:00"}},
        {"45", "Asia/Tokyo", "0900-1130S1230-1500:23456",
         {"2025-01-06 09:00", "2025-01-06 09:45", "2025-01-06 10:30", "2025-01-06 11:15", "2025-01-06 13:00",
          "2025-01-06 13:45", "2025-01-06 14:30", "2025-01-07 09:00"}},
        // A day has 205 bars of 7 minutes and a last one of 5.
        {"7", "UTC", "24x7",
         {"2025-01-06 23:41", "2025-01-06 23:48", "2025-01-06 23:55", "2025-01-07 00:00", "2025-01-07 00:07"}},
        // Several days, across a change of the clock. 8 March 2026 is a Sunday,
        // so its bar opens on the Monday, and so does the one of 14 to 16 March.
        {"2D", "America/New_York", "0930-1600:23456",
         {"2026-03-04 09:30", "2026-03-06 09:30", "2026-03-09 09:30", "2026-03-10 09:30", "2026-03-12 09:30"}},
        {"3D", "America/New_York", "0930-1600:23456",
         {"2026-03-02 09:30", "2026-03-05 09:30", "2026-03-09 09:30", "2026-03-11 09:30", "2026-03-16 09:30"}},
        {"2D", "Asia/Novosibirsk", "24x7", {"2016-07-21 00:00", "2016-07-23 00:00", "2016-07-25 00:00"}},
        // Several days, without the weekend and across a new year. 1 January
        // 2028 is a Saturday.
        {"2D", "UTC", "24x7:23456",
         {"2025-01-03 00:00", "2025-01-06 00:00", "2025-01-07 00:00", "2025-01-09 00:00"}},
        {"3D", "UTC", "24x7", {"2025-12-27 00:00", "2025-12-30 00:00", "2026-01-01 00:00", "2026-01-04 00:00"}},
        {"7D", "UTC", "24x7:23456",
         {"2027-12-24 00:00", "2027-12-31 00:00", "2028-01-03 00:00", "2028-01-10 00:00"}},
        // Weeks, across a change of the clock.
        {"W", "Europe/Paris", "24x7", {"2025-03-24 00:00", "2025-03-31 00:00", "2025-04-07 00:00"}},
        {"2W", "America/New_York", "24x7", {"2025-02-24 00:00", "2025-03-10 00:00", "2025-03-24 00:00"}},
        // Months and quarters. 1 June 2025 is a Sunday.
        {"M", "UTC", "0930-1600:23456", {"2025-05-01 09:30", "2025-06-02 09:30", "2025-07-01 09:30"}},
        {"3M", "America/New_York", "24x7", {"2025-01-01 00:00", "2025-04-01 00:00", "2025-07-01 00:00"}},
        // A script's chart. The first Mondays are 6 January 2025 and 5 January
        // 2026, so the bar of 29 December holds one week.
        {"3W", "America/New_York", "24x7",
         {"2025-12-08 00:00", "2025-12-29 00:00", "2026-01-05 00:00", "2026-01-26 00:00"}, true},
        // Its months begin anew with January: the bar of November holds two.
        {"5M", "America/New_York", "24x7",
         {"2025-06-01 00:00", "2025-11-01 00:00", "2026-01-01 00:00", "2026-06-01 00:00"}, true},
        // Days: a zone that moves for good on 1 March, and one of the far future.
        {"D", "Asia/Almaty", "24x7",
         {"2024-02-28 00:00", "2024-02-29 00:00", "2024-03-01 00:00", "2024-03-02 00:00"}},
        {"D", "America/New_York", "24x7", {"2040-03-10 00:00", "2040-03-11 00:00", "2040-03-12 00:00"}},
    };
    // Every way to name a zone.
    for (const auto* timezone : {"US/Eastern", "EST5EDT", "EST5EDT,M3.2.0,M11.1.0", "Australia/Lord_Howe", "UTC",
                                 "Etc/UTC", "UTC+05:30", "EST5", "Asia/Taipei", "Asia/Kolkata"})
        charts.push_back({"D", timezone, "24x7", {"2025-03-08 00:00", "2025-03-09 00:00", "2025-03-10 00:00"}});
    for (const auto& chart : charts)
        if (!admits([&] { start(chart); })) {
            std::cerr << "FAIL " << chart.timeframe << ' ' << chart.timezone << ' ' << chart.session << " from "
                      << chart.opens.front() << '\n';
            ++failures;
        }

    // A bar that begins inside one of the calendar's, and one that is missing.
    CHECK(throws_containing([] { start({"60", "America/New_York", "0930-1600:23456", {"2025-03-07 10:00"}}); },
                            "not aligned"));
    CHECK(throws_containing(
        [] { start({"240", "America/New_York", "24x7", {"2025-03-09 00:00", "2025-03-09 04:00"}}); }, "not aligned"));
    CHECK(throws_containing(
        [] { start({"240", "America/New_York", "24x7", {"2025-03-09 00:00", "2025-03-09 09:00"}}); },
        "in-session gap"));

    // Behind a holiday a feed's week opens on Tuesday, the 21st, and its January
    // on the 2nd. A native configuration has the calendar's own labels.
    static constexpr const char* hours = "0930-1600:23456";
    for (const Chart& chart : {Chart{"W", "UTC", hours, {"2025-01-13 09:30", "2025-01-21 09:30", "2025-01-27 09:30"}},
                               Chart{"M", "UTC", hours, {"2024-12-02 09:30", "2025-01-02 09:30", "2025-02-03 09:30"}}}) {
        CHECK(admits([&] { start(chart, false); }));
        CHECK(throws_containing([&] { start(chart); }, "not aligned"));
    }
    // A feed's label opens a trading day too, and each week has one bar.
    CHECK(throws_containing([] { start({"W", "UTC", hours, {"2025-01-13 09:30", "2025-01-21 10:30"}}, false); },
                            "not aligned"));
    CHECK(throws_containing([] { start({"W", "UTC", hours, {"2025-01-21 09:30", "2025-01-22 09:30"}}, false); },
                            "overlap"));
    CHECK(throws_containing([] { start({"W", "UTC", hours, {"2025-01-13 09:30", "2025-01-28 09:30"}}, false); },
                            "in-session gap"));
    auto n = complete_native();
    n.timezone = "Invalid/Timezone";
    CHECK(throws_containing([&] { require_native_warmup(n, {bar(0)}); }, "calendar validation failed"));
}

// A script's days, weeks and months have the stamps of their source: where the night in front of the day opens, at the
// opening by day, at midnight by the exchange's clock or by UTC, or at the close. A run over history takes them all, and
// so does the warmup of a live run, also where the clocks change between two of them. It refuses a second bar of one
// day and names a missing one by the opening of its trading.
void warmup_takes_each_stamp_of_a_day() {
    constexpr const char *zone = "Asia/Taipei", *night_first = "1500-0500,0845-1345:23456",
                         *day_first = "0845-1345,1500-0500:23456";
    using Stamps = std::vector<const char*>;
    // From Thursday, 9 January 2025, to Tuesday, and the weeks from 6 January on. Monday's night is Friday's evening, and
    // in the second file it hasn't traded, so that Monday's bar opens by day. In the third one, and in the second one of
    // weeks, the market has it on Sunday's evening, whatever the hours say.
    const std::vector<Stamps> days{{"2025-01-08 15:00", "2025-01-09 15:00", "2025-01-10 15:00", "2025-01-13 15:00"},
                                   {"2025-01-08 15:00", "2025-01-09 15:00", "2025-01-13 08:45", "2025-01-13 15:00"},
                                   {"2025-01-08 15:00", "2025-01-09 15:00", "2025-01-12 15:00", "2025-01-13 15:00"},
                                   {"2025-01-09 08:45", "2025-01-10 08:45", "2025-01-13 08:45", "2025-01-14 08:45"},
                                   {"2025-01-09 00:00", "2025-01-10 00:00", "2025-01-13 00:00", "2025-01-14 00:00"},
                                   {"2025-01-09 08:00", "2025-01-10 08:00", "2025-01-13 08:00", "2025-01-14 08:00"},
                                   {"2025-01-09 13:45", "2025-01-10 13:45", "2025-01-13 13:45", "2025-01-14 13:45"}},
        weeks{{"2025-01-03 15:00", "2025-01-10 15:00", "2025-01-17 15:00"},
              {"2025-01-05 15:00", "2025-01-12 15:00", "2025-01-19 15:00"},
              {"2025-01-06 08:45", "2025-01-13 08:45", "2025-01-20 08:45"},
              {"2025-01-06 00:00", "2025-01-13 00:00", "2025-01-20 00:00"},
              {"2025-01-06 08:00", "2025-01-13 08:00", "2025-01-20 08:00"},
              {"2025-01-10 13:45", "2025-01-17 13:45", "2025-01-24 13:45"}};
    std::vector<Chart> charts{
        // New York's clocks go back on 3 November 2024. Midnight in UTC is 20:00 there on the evening before, and 19:00
        // from then on.
        {"D", "America/New_York", "0930-1600", {"2024-11-01 00:00", "2024-11-04 00:00", "2024-11-05 00:00"}, true},
        {"D", "America/New_York", "0400-2000", {"2024-10-31 20:00", "2024-11-03 19:00", "2024-11-04 19:00"}, true},
        // 1 February and 1 March 2025 are Saturdays.
        {"M", zone, night_first, {"2025-01-01 00:00", "2025-02-01 00:00", "2025-03-01 00:00"}, true},
        // Sunday's evening in winter. In summer it is midnight in UTC.
        {"D", "America/Chicago", "1900-0745,0830-1320:23456",
         {"2024-01-03 19:00", "2024-01-04 19:00", "2024-01-07 19:00", "2024-01-08 19:00"}, true},
        {"D", "America/Chicago", "1900-0745U0830-1320:23456",
         {"2024-01-03 19:00", "2024-01-04 19:00", "2024-01-07 19:00", "2024-01-08 19:00"}, true}};
    for (const char* hours : {night_first, day_first}) {
        for (const auto& stamps : days) charts.push_back({"D", zone, hours, stamps, true});
        for (const auto& stamps : weeks) charts.push_back({"W", zone, hours, stamps, true});
    }
    for (const auto& chart : charts)
        if (!admits([&] { start(chart); })) {
            std::cerr << "FAIL " << chart.timeframe << ' ' << chart.timezone << ' ' << chart.session << " from "
                      << chart.opens.front() << '\n';
            ++failures;
        }

    const auto refused = [&](Stamps stamps, const char* why) {
        return throws_containing([&] { start({"D", zone, day_first, stamps, true}); }, why);
    };
    CHECK(refused({"2025-01-09 00:00", "2025-01-09 08:45"}, "overlap"));
    // Friday's bar is missing, and its trading opens on Thursday.
    for (const Stamps& stamps : {Stamps{"2025-01-09 08:45", "2025-01-13 08:45"},
                                 Stamps{"2025-01-09 00:00", "2025-01-13 00:00"}})
        CHECK(refused(stamps, "the first missing bar opens at 2025-01-09 15:00 (Asia/Taipei)"));
}

}  // namespace

int main() {
    legacy_identity_golden();
    parse_refusals();
    explicit_cli();
    native_history_gaps();
    warmup_takes_what_history_takes();
    warmup_refusal_reasons();
    a_warmup_beside_the_grid();
    daily_dst_continuity();
    timezone_identity();
    native_identity_changes();
    closing_prints_setting();
    warmup_opens_where_the_calendar_does();
    warmup_takes_each_stamp_of_a_day();
    if (failures) {
        std::cerr << "test_native_live_startup failures: " << failures << '\n';
        return 1;
    }
    std::cout << "test_native_live_startup: OK\n";
    return 0;
}
