// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "report_modes_fix_fixture.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr Bar bars[] = {
    {100, 100, 100, 100, 1, 60'000},
    {100, 100, 100, 100, 1, 120'000},
    {100, 100, 100, 100, 1, 180'000},
    {100, 100, 100, 100, 1, 240'000},
};

// A missing last trade must allow the first order. Observe both the call
// and the next open so a skipped order cannot look like a delayed fill.
struct Entries : source::PineStrategyHost {
    using Orders = std::vector<std::pair<int, std::string>>;
    Orders placed, filled;

    explicit Entries(int limit) {
        source::PineStrategyConfig config;
        config.pyramiding = limit;
        configure_pine_strategy(config);
    }

    void enter(const char* id, bool buy) {
        strategy_entry(id, buy);
        placed.emplace_back(pine_bar_index(), id);
    }

    void observe() {
        if (open_trade_entry_bar_index(0) == pine_bar_index())
            filled.emplace_back(pine_bar_index(), signed_position_size() > 0 ? "Long" : "Short");
    }
};

struct Alternate final : Entries {
    Alternate() : Entries(1) {}
    void on_source_bar(const Bar&) override {
        observe();
        const double last = closed_trade_size(trade_count() - 1);
        if (signed_position_size() == 0 && last <= 0) enter("Long", true);
        if (signed_position_size() == 0 && last > 0) enter("Short", false);
        if (pine_bar_index() % 5 == 4) strategy_close_all();
    }
};

struct AddBelowOnePercent final : Entries {
    AddBelowOnePercent() : Entries(3) {}
    void on_source_bar(const Bar&) override {
        observe();
        if (open_trade_profit_percent(position_entry_count_ - 1) < 1) enter("Long", true);
    }
};

struct EnterWhileNoneIsOpen final : Entries {
    EnterWhileNoneIsOpen() : Entries(3) {}
    void on_source_bar(const Bar&) override {
        observe();
        if (open_trade_size(0) == 0) enter("Long", true);
    }
};

bool first_orders() {
    Bar prices[12];
    for (int i = 0; i < 12; ++i) prices[i] = {100, 100, 100, 100, 1, (i + 1) * 60'000};
    Alternate alternate;
    alternate.run(prices, 12, "1", "1");
    // Each close fills five bars after the preceding entry was placed.
    bool ok = alternate.last_error().empty()
        && alternate.placed == Entries::Orders{{0, "Long"}, {5, "Short"}, {10, "Long"}}
        && alternate.filled == Entries::Orders{{1, "Long"}, {6, "Short"}, {11, "Long"}};
    if (!ok) std::cerr << "FAIL expected long, short, long on bars 0, 5, 10 and fills on 1, 6, 11: "
                       << alternate.last_error() << '\n';

    // The first fill gains two percent, so no second order is due.
    prices[1] = {100, 102, 100, 102, 1, 120'000};
    AddBelowOnePercent add;
    add.run(prices, 2, "1", "1");
    if (!add.last_error().empty() || add.placed != Entries::Orders{{0, "Long"}}
        || add.filled != Entries::Orders{{1, "Long"}}) {
        std::cerr << "FAIL expected the first long on bar 0 and its fill on bar 1: "
                  << add.last_error() << '\n';
        ok = false;
    }

    // The size is zero until the first lot stands, then no order follows.
    EnterWhileNoneIsOpen first;
    first.run(prices, 3, "1", "1");
    if (!first.last_error().empty() || first.placed != Entries::Orders{{0, "Long"}}
        || first.filled != Entries::Orders{{1, "Long"}}) {
        std::cerr << "FAIL expected one long, asked for on bar 0 while no trade was open: "
                  << first.last_error() << '\n';
        ok = false;
    }
    return ok;
}

// Cancelling the stop lets the next close request the original eight
// units again. The part left after closing the position opens a new lot.
struct CloseAfterCancel final : source::PineStrategyHost {
    bool buy;
    double first_qty;
    std::uint64_t site;
    std::string comment;

    CloseAfterCancel(bool buy, double first_qty, std::uint64_t site, const char* comment)
        : buy(buy), first_qty(first_qty), site(site), comment(comment) {
        source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", buy, missing, missing, 8);
        if (pine_bar_index() == 1) strategy_exit("X", "L", missing, buy ? 50 : 150);
        if (pine_bar_index() == 2) {
            strategy_close("L", "", first_qty, missing, false, 1);
            strategy_cancel("X");
            if (site) strategy_close("L", comment, missing, missing, false, site);
            else strategy_close_all(comment);
        }
    }

    bool read(const char* id, const char* text, int units) const {
        const int actions = stream_order_actions_len();
        if (live_position_size() != units || position_entry_count_ != 1 || actions < 1) {
            std::cerr << "NOT COMPARED " << id << ": units " << live_position_size() << '/' << units
                      << ", lots " << position_entry_count_ << "/1, actions " << actions << "/at least 1\n";
            return false;
        }
        const auto action = stream_order_action_at(actions - 1);
        const auto actual = open_trade_entry_comment(0);
        if (action.is_entry && action.order_id == id && action.comment == text
            && open_trade_entry_id(0) == id && actual == text && open_trade_entry_comment(na<int>()) == text
            && open_trade_entry_id_text(0) == id && open_trade_entry_comment_text(0) == text)
            return true;
        std::cerr << "FAIL " << units << " units: expected " << id << " / " << text << ", got "
                  << open_trade_entry_id(0) << " / " << actual << ", action " << action.order_id
                  << " / " << action.comment << '\n';
        return false;
    }

    bool play(const char* id, const char* text, int excess) {
        if (!stream_begin(bars, 1, "1", "1") || !stream_push_bar(bars[1])) {
            std::cerr << "NOT COMPARED " << id << ": expected entry bar, got " << last_error() << '\n';
            return false;
        }
        bool ok = read("L", "L", buy ? 8 : -8);
        stream_order_actions_clear();
        if (!stream_push_bar(bars[2]) || !stream_push_bar(bars[3])) {
            std::cerr << "NOT COMPARED " << id << ": expected close fills, got " << last_error() << '\n';
            return false;
        }
        ok &= read(id, text, buy ? -excess : excess);
        return stream_end(false) && ok;
    }
};

bool cancelled_stop(bool buy) {
    // TradingView uses the written close's number for its id, but the
    // trade list's name for its comment unless the caller supplied one.
    constexpr auto name = "Close entry(s) order L";
    constexpr auto position = "Close position order";
    bool ok = CloseAfterCancel(buy, missing, 2, "").play("Close entry(s) order strategy.close_1", name, 8);
    ok &= CloseAfterCancel(buy, 3, 4, "").play("Close entry(s) order strategy.close_3", name, 3);
    ok &= CloseAfterCancel(buy, missing, 3, "mine").play("Close entry(s) order strategy.close_2", "mine", 8);
    ok &= CloseAfterCancel(buy, missing, 0, "").play(position, position, 8);
    ok &= CloseAfterCancel(buy, missing, 0, "mine").play(position, "mine", 8);
    return ok;
}

struct Case {
    const char* entry;
    bool buy;
    std::string comment;
    bool split;
    std::string name;
    const char* target = entry; // nullptr sends a position close.
};

struct Script : source::PineStrategyHost {
    explicit Script(const Case& input) : input(input) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry(input.entry, input.buy, missing, missing, 5);
        if (pine_bar_index() == 1) {
            // Cancelling the resting order restores five units for sizing.
            // The first order still takes three, leaving two for the close.
            strategy_order("trim", !input.buy, 3);
            strategy_order("rest", input.buy, 1, input.buy ? 50 : 150);
            strategy_cancel("rest");
            if (input.target)
                strategy_close(input.target, input.comment, input.split ? 1 : missing, missing, false, 1);
            else
                strategy_close_all(input.comment);
            if (input.split) strategy_close(input.entry, input.comment, 4, missing, false, 2);
        }
        if (pine_bar_index() == 2) {
            open_id = open_trade_entry_id(0);
            open_text = open_trade_entry_comment(0);
            strategy_close_all();
        }
        if (pine_bar_index() == 3) {
            const int last = trade_count() - 1;
            closed_id = closed_trade_entry_id(last);
            closed_text = closed_trade_entry_comment(last);
        }
    }

    using PineStrategyHost::open_trade_entry_id;
    const Case& input;
    std::string open_id, open_text, closed_id, closed_text;
};

// Summary and streamed reports require a host without an array presenter.
struct WithoutArrays final : Script {
    using Script::Script;
    void present_report(ReportC*) const override {}
    bool report_presenter_supports_non_full() const noexcept override { return true; }
};

bool terminal(const Case& input, const char* order, const char* label, int count = 3) {
    namespace fixture = report_modes_fix;
    const int index = count == 2 ? 0 : 2;
    const auto& text = input.comment.empty() ? input.name : input.comment;
    bool ok = true;
    const auto expect = [&](const char* route, const char* field, const std::string& got,
                            const std::string& want) {
        if (got == want) return;
        std::cerr << "FAIL " << label << ' ' << route << ' ' << field << ": '" << got
                  << "'/'" << want << "'\n";
        ok = false;
    };
    const auto read = [&](Script& host, const char* route, const ReportC& report) {
        if (!host.last_error().empty() || host.report_trade_count() != index + 1
            || report.total_trades != index + 1 || host.closed_trade_count() != std::size_t(index)) {
            std::cerr << "NOT COMPARED " << label << ' ' << route << ": rows "
                      << host.report_trade_count() << '/' << index + 1 << ", total "
                      << report.total_trades << '/' << index + 1 << ", closed "
                      << host.closed_trade_count() << '/' << index << ", error '"
                      << host.last_error() << "'/''\n";
            return false;
        }
        const auto row = host.get_report_trade(index);
        if (!row.open_at_end || row.qty != (index ? 3 : 5)) {
            std::cerr << "NOT COMPARED " << label << ' ' << route << ": open "
                      << row.open_at_end << "/1, units " << row.qty << '/' << (index ? 3 : 5) << '\n';
            return false;
        }
        expect(route, "open trade", host.open_trade_entry_id(0), order);
        expect(route, "entry id", row.entry_id, input.name);
        expect(route, "entry comment", row.entry_comment, text);
        const auto& borrowed = host.materialize_report_trade(index);
        expect(route, "borrowed id", borrowed.entry_id, input.name);
        expect(route, "borrowed comment", borrowed.entry_comment, text);
        auto* handle = static_cast<BacktestEngine*>(&host);
        const auto* id = strategy_closed_trade_entry_id(handle, index);
        const auto* note = strategy_closed_trade_entry_comment(handle, index);
        expect(route, "C id", id ? id : "<null>", input.name);
        expect(route, "C comment", note ? note : "<null>", text);
        return true;
    };

    {
        Script host(input);
        host.run(bars, count, "1", "1");
        fixture::Report full;
        host.fill_report(&full.value);
        if (!read(host, "full", full.value)) return false;
    }
    {
        Script host(input);
        fixture::Report live;
        if (!host.stream_begin(bars, count - 1, "1", "1") || !host.stream_push_bar(bars[count - 1])
            || strategy_stream_fill_report(static_cast<BacktestEngine*>(&host),
                                           reinterpret_cast<pf_report_t*>(&live.value)) != 0) {
            std::cerr << "NOT COMPARED " << label << " live: snapshot failed/expected success, error '"
                      << host.last_error() << "'/''\n";
            return false;
        }
        if (!read(host, "live", live.value) || !host.stream_end(false)) return false;
    }
    for (auto mode : {ReportMode::SUMMARY_ONLY, ReportMode::STREAMED}) {
        WithoutArrays host(input);
        const bool streamed = mode == ReportMode::STREAMED;
        const char* route = streamed ? "streamed" : "summary";
        const auto path = streamed ? fixture::sink_path(label) : std::string{};
        if (streamed) fixture::install_sink(host, path);
        const int status = host.set_report_mode_v1(mode);
        fixture::Envelope report;
        if (status == PF_REPORT_MODE_ACCEPTED) host.run(bars, count, "1", "1");
        const int result = status == PF_REPORT_MODE_ACCEPTED
            ? host.fill_report_envelope_v1(&report.value) : status;
        if (result != PF_REPORT_MODE_ACCEPTED || !report.value.metadata.complete) {
            std::cerr << "NOT COMPARED " << label << ' ' << route << ": status " << result
                      << '/' << PF_REPORT_MODE_ACCEPTED << ", complete " << report.value.metadata.complete
                      << "/1, error '" << host.last_error() << "'/''\n";
            return false;
        }
        if (!read(host, route, report.value.report)) return false;
        if (!streamed) continue;
        const auto receipt = fixture::receipt(host);
        const auto bytes = fixture::read_sink(path);
        const auto start = bytes.find("[\"T\"," + std::to_string(index + 1) + ",");
        if (!receipt.complete || receipt.count_t != index + 1 || start == std::string::npos) {
            std::cerr << "NOT COMPARED " << label << " sink: complete " << receipt.complete
                      << "/1, rows " << receipt.count_t << '/' << index + 1 << ", last row "
                      << (start != std::string::npos) << "/1\n";
            return false;
        }
        const auto line = bytes.substr(start, bytes.find('\n', start) - start);
        // After the open mark, the first quoted field is the entry id.
        const auto at = line.find('"', line.find(",true,"));
        expect(route, "T entry id", at == std::string::npos ? line
               : line.substr(at + 1, line.find('"', at + 1) - at - 1), input.name);
    }
    return ok;
}

bool check(const Case& input) {
    Script host(input);
    const int opened = input.split ? 3 : 2; // Trim, one or two closes, then the opening.
    if (!host.stream_begin(bars, 2, "1", "1") || !host.stream_push_bar(bars[2])
        || host.live_position_size() != (input.buy ? -3 : 3)
        || host.stream_order_actions_len() != opened + 1) {
        std::cerr << "Expected three units on the other side: " << host.last_error() << '\n';
        return false;
    }
    const auto& name = input.name;
    const auto& text = input.comment.empty() ? name : input.comment;
    bool ok = true;
    const auto expect = [&](const char* field, const std::string& actual, const std::string& expected) {
        if (actual == expected) return;
        std::cerr << field << ": got '" << actual << "', expected '" << expected << "'\n";
        ok = false;
    };
    const std::string K0 = input.target ? "Close entry(s) order strategy.close_0" : "Close position order";
    const std::string K1 = "Close entry(s) order strategy.close_1";
    const auto& open_name = input.split ? K1 : K0;
    // The lot keeps the opening order's id.
    expect("open entry id", host.open_id, open_name);
    // expectation corrected: order id -> trade name, because TradingView uses the listed name for a blank comment.
    expect("open entry comment", host.open_text, text);
    expect("preceding order", host.stream_order_action_at(0).order_id, "trim");
    for (int i = 1; i <= opened; ++i) {
        const auto& action = host.stream_order_action_at(i);
        if (action.is_entry != (i == opened)) return false;
        expect(action.is_entry ? "opening action" : "closing action", action.order_id, i == 1 ? K0 : open_name);
        // expectation corrected: order id -> trade name, because both sides of a fill share its comment.
        expect("action comment", action.comment, text);
    }
    const auto lot = host.stream_order_action_at(opened).entry_incarnation;
    host.stream_order_actions_clear();
    if (!host.stream_push_bar(bars[3]) || host.live_position_size() != 0
        || host.trade_count() != opened + 1 || host.stream_order_actions_len() != 1) {
        std::cerr << "Expected the excess lot to close: " << host.last_error() << '\n';
        return false;
    }
    const auto& finish = host.stream_order_action_at(0);
    if (finish.is_entry || !lot || finish.entry_incarnation != lot) return false;
    expect("close all action", finish.order_id, "Close position order");
    if (!host.stream_end(false)) return false;
    expect("closed entry id", host.closed_id, name);
    expect("closed entry comment", host.closed_text, text);
    const auto& row = host.materialize_report_trade(opened);
    if (row.entry_incarnation != lot || row.is_long == input.buy) return false;
    expect("report entry id", row.entry_id, name);
    expect("report entry comment", row.entry_comment, text);
    auto* handle = static_cast<BacktestEngine*>(&host);
    const char* id = strategy_closed_trade_entry_id(handle, opened);
    const char* entry_comment = strategy_closed_trade_entry_comment(handle, opened);
    expect("C entry id", id ? id : "<null>", name);
    expect("C entry comment", entry_comment ? entry_comment : "<null>", text);
    return ok;
}
} // namespace

int main() {
    bool ok = first_orders();
    ok &= cancelled_stop(true);
    ok &= cancelled_stop(false);
    // Actions and open lots keep the order id. Report rows name the target.
    const bool blank = check({"Up", true, "", false, "Close entry(s) order Up"});
    const bool commented = check({"Down", false, "turn around", false, "Close entry(s) order Down"});
    const bool two_sites = check({"Up", true, "", true, "Close entry(s) order Up"});
    constexpr auto first = "Close entry(s) order strategy.close_0";
    constexpr auto position = "Close position order";
    const Case named{"L", true, "", false, "Close entry(s) order L"};
    const Case empty{"L", true, "", false, position, ""};
    const Case all{"L", true, "", false, position, nullptr};
    ok &= blank && commented && two_sites;
    ok &= check(named);
    ok &= check(empty);
    ok &= check(all);
    ok &= terminal(named, first, "named");
    ok &= terminal(empty, first, "empty");
    ok &= terminal(all, position, "all");
    ok &= terminal({"L", true, "turn", false, named.name}, first, "comment");
    ok &= terminal({first, true, "", false, first}, first, "ordinary", 2);
    if (ok) report_modes_fix::fixture_directory().remove_on_success();
    return ok ? 0 : 1;
}
