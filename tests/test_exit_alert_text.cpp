// A grouped exit remembers each order's price, units, comment and alert text.
// Called again with the same terms, it keeps the units its group left it.
// A change of text restores the units and puts the enlarged order at the back.
//
// Prices and texts are made up; the tick and the unit step are 1. Prices are
// written for a long position. A short one mirrors them at 100.

#include "order_link_replay.hpp"

#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1'704'067'200'000; // midnight, UTC
int failures = 0;

template<class Got, class Expected>
void expect(const std::string& row, const char* what, const Got& got, const Expected& expected) {
    if (got == expected) return;
    ++failures;
    std::cerr << "FAIL " << row << ": " << what << " [" << got << "], expected [" << expected << "]\n";
}

struct Exit {
    std::string id;
    double units = none, percent = none;
    double limit = none, stop = none;
    double start = none, offset = none; // a trail's start price, and its distance in ticks
    std::string group = "pair", comment = "note";
    std::optional<std::string> comment_loss;
    std::string alert_message, alert_profit, alert_loss, alert_trailing;
};
using Text = std::string Exit::*;

Exit named(const char* id, double units = none) {
    Exit x;
    x.id = id;
    x.units = units;
    return x;
}

struct Host final : source::PineStrategyHost {
    using source::PineStrategyHost::broker_state_hash;
    using Script = std::function<void(Host&, int)>;
    const bool buy;
    const Script script;
    std::string fill_comments;
    int alerts_made = 0;

    Host(bool long_side, Script calls) : buy(long_side), script(std::move(calls)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    double at(double price) const { return buy ? price : 200 - price; }

    void on_source_bar(const Bar&) override { script(*this, pine_bar_index()); }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "L") fill_comments += fill.request().comment + ' ';
    }

    void open(double units) { strategy_entry("L", buy, none, none, units); }

    void send(const Exit& x, const char* from = "L") {
        strategy_exit_with_leg_comments(x.id, from, at(x.limit), at(x.stop), none, x.offset, at(x.start),
                                        x.percent, x.comment, x.units, x.group, none, none,
                                        std::nullopt, x.comment_loss, std::nullopt,
                                        [&]() -> source::ExitAlertTexts {
                                            ++alerts_made;
                                            return {x.alert_message, x.alert_profit,
                                                    x.alert_loss, x.alert_trailing};
                                        });
    }

    // One bar for each price: it opens at the last one and closes at this one.
    void play(const std::vector<double>& prices) {
        std::vector<Bar> bars;
        double last = at(prices.front());
        for (double price : prices) {
            price = at(price);
            bars.push_back({last, std::max(last, price), std::min(last, price), price, 1,
                            day + minute * static_cast<std::int64_t>(bars.size())});
            last = price;
        }
        run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    }

    // Every sale in its order, such as "X 3 at 104 note, Y 4 at 90 note".
    std::string sales(const std::string& row) const {
        std::ostringstream out;
        std::string comments;
        for (int i = 0; i < trade_count(); ++i) {
            const auto trade = get_trade(i);
            if (i) out << ", ";
            out << trade.exit_id << ' ' << trade.qty << " at " << at(trade.exit_price) << ' '
                << trade.exit_comment;
            comments += trade.exit_comment + ' ';
        }
        expect(row, "the run's error is", last_error(), "");
        expect(row, "the fills show", fill_comments, comments);
        return out.str();
    }

    // What the run keeps for its texts, in memory and in files, above the
    // window that the memory plan counts for them.
    std::size_t bytes_above_the_window() {
        auto& r = source::OrderLinkTest::active(link_);
        const std::size_t kept = r.note_pool->allocate(0) + r.borrowed.save(std::string_view("?")).offset;
        return kept - std::min(kept, r.windows.note_window_bytes);
    }
};

// Of 10 units X takes 3 at the near price, and the group leaves Y 4 of its 7.
// At that close Y is called once more. Then the price goes to Y's order.
std::string second_call(const std::string& row, bool buy, const Exit& x, const Exit& first,
                        const Exit& second, double near, double far) {
    Host host(buy, [&](Host& h, int bar) {
        if (bar == 0) h.open(10);
        if (bar == 1) h.send(x), h.send(first);
        if (bar == 2) h.send(second);
    });
    host.play({100, 100, near, far, far});
    return host.sales(row);
}

std::string side(bool buy) { return buy ? "long, " : "short, "; }

void when_text_is_made() {
    Host host(true, [](Host& h, int bar) {
        const auto row = "bar " + std::to_string(bar) + ", ";
        const auto check = [&](const char* name, const Exit& x, const char* from, int calls) {
            const int before = h.alerts_made;
            h.send(x, from);
            expect(row + name, "maker calls", h.alerts_made - before, calls);
        };
        // Flat for two bars, a waiting entry at the third close, then an open lot.
        if (bar == 2) h.open(10);
        expect(row + "position", "units", h.live_position_size(), bar > 2 ? 10 : 0);
        auto x = named("X", 2);
        x.limit = 110;
        x.stop = 90;
        check("no such entry", x, "missing", 0);
        check("group", x, "L", bar >= 2 ? 1 : 0);
        check("same call again", x, "L", bar >= 2 ? 1 : 0);
        x.group.clear();
        x.id = "Y";
        check("no group", x, "L", 0);
    });
    host.play({100, 100, 100, 100, 100, 100});
    // Two calls at the waiting entry and two at each of three open bars.
    expect("one waiting and three open", "maker calls", host.alerts_made, 2 + 3 * 2);
    expect("out of reach", "sales are", host.sales("out of reach"), "");
}

// Recorded on TradingView, each row in 75 of 75 cycles. Its last row there,
// disable_alert, reaches no engine call, so it is the first row here.
void recorded_table(bool buy) {
    const struct {
        const char* name;
        std::function<void(Exit&)> change;
        const char* sale;
    } rows[] = {
        {"the same call", [](Exit&) {}, "4 at 90 note"},
        {"qty_percent = 100", [](Exit& y) { y.percent = 100; }, "4 at 90 note"},
        {"qty = 7", [](Exit& y) { y.units = 7; }, "4 at 90 note"},
        {"an alert_profit", [](Exit& y) { y.alert_profit = "profit"; }, "4 at 90 note"},
        {"a far limit as well", [](Exit& y) { y.limit = 130; }, "4 at 90 note"},
        {"another comment", [](Exit& y) { y.comment = "other"; }, "7 at 90 other"},
        {"a comment_loss", [](Exit& y) { y.comment_loss = "loss"; }, "7 at 90 loss"},
        {"another stop", [](Exit& y) { y.stop = 91; }, "7 at 91 note"},
        {"another group name", [](Exit& y) { y.group = "other"; }, "7 at 90 note"},
        // red before: 4, because the call lost the text
        {"another alert_message", [](Exit& y) { y.alert_message = "second"; }, "7 at 90 note"},
    };
    auto x = named("X", 3);
    x.limit = 104;
    auto first = named("Y");
    first.stop = 90;
    first.alert_message = "first";
    for (const auto& row : rows) {
        auto second = first;
        row.change(second);
        expect(side(buy) + row.name, "sales are",
               second_call(row.name, buy, x, first, second, 104, 90),
               std::string("X 3 at 104 note, Y ") + row.sale);
    }
}

// Derived from the rule: a leg carries its own alert text if it has one, else
// alert_message, and only the text that it carries counts.
void text_of_a_leg(bool buy) {
    const struct {
        const char* name;
        Text own;
        double x_limit, x_stop;
        double limit, stop, start, offset;
        double near, far;
    } legs[] = {
        {"limit", &Exit::alert_profit, 103, none, 106, none, none, none, 103, 106},
        {"stop", &Exit::alert_loss, none, 97, none, 94, none, none, 97, 94},
        // The trail starts at the call. Its best price is 100, so it sells at 100 - 6 = 94.
        {"trail", &Exit::alert_trailing, none, 97, none, none, 100, 6, 97, 94},
    };
    const struct {
        const char* name;
        const char *message, *own;           // the first call
        const char *next_message, *next_own; // the second
        int units;
    } rows[] = {
        {"own text changes", "", "a", "", "b", 7},                         // red before: 4
        {"alert_message changes, own text stays", "a", "own", "b", "own", 4},
        {"alert_message changes, no own text", "a", "", "b", "", 7},       // red before: 4
        {"own text takes over the same words", "a", "", "b", "a", 4},
    };
    for (const auto& leg : legs) {
        auto x = named("X", 3);
        x.limit = leg.x_limit;
        x.stop = leg.x_stop;
        auto y = named("Y");
        y.limit = leg.limit;
        y.stop = leg.stop;
        y.start = leg.start;
        y.offset = leg.offset;
        for (const auto& row : rows) {
            auto first = y, second = y;
            first.alert_message = row.message;
            first.*leg.own = row.own;
            second.alert_message = row.next_message;
            second.*leg.own = row.next_own;
            const auto name = side(buy) + leg.name + ", " + row.name;
            std::ostringstream wanted;
            wanted << "X 3 at " << leg.near << " note, Y " << row.units << " at " << leg.far << " note";
            expect(name, "sales are", second_call(name, buy, x, first, second, leg.near, leg.far),
                   wanted.str());
        }
    }
}

// Derived from the rule: Y has a limit at 106 and a stop at 94. A text of one
// leg makes that leg's order anew and leaves the other order as it stands.
void text_of_the_other_leg(bool buy) {
    const struct {
        const char* name;
        Text text;
        int at_limit, at_stop;
    } rows[] = {
        {"alert_profit", &Exit::alert_profit, 7, 4},   // red before: 4, 4
        {"alert_loss", &Exit::alert_loss, 4, 7},       // red before: 4, 4
        {"alert_trailing", &Exit::alert_trailing, 4, 4},
        {"alert_message", &Exit::alert_message, 7, 7}, // red before: 4, 4
    };
    auto x = named("X", 3);
    x.limit = 103;
    auto first = named("Y");
    first.limit = 106;
    first.stop = 94;
    for (const auto& row : rows) {
        auto second = first;
        second.*row.text = "text";
        for (const double far : {106.0, 94.0}) {
            const auto name = side(buy) + row.name + (far > 100 ? " at the limit" : " at the stop");
            std::ostringstream wanted;
            wanted << "X 3 at 103 note, Y " << (far > 100 ? row.at_limit : row.at_stop) << " at " << far
                   << " note";
            expect(name, "sales are", second_call(name, buy, x, first, second, 103, far), wanted.str());
        }
    }
}

// Derived from the rule. X asks for 6 at 110. On each of two bars a neighbour
// in its group sells 1, so X stands at one unit less. At that close a rival
// takes its turn at 110, and then X is called again.
void beside_rivals(bool buy) {
    const auto sales = [&](bool changes) {
        const auto waiting = [](const char* id, double units, double limit, const char* group) {
            auto x = named(id, units);
            x.limit = limit;
            x.group = group;
            return x;
        };
        Host host(buy, [&](Host& h, int bar) {
            if (bar == 0) h.open(20);
            if (bar == 1) {
                h.send(waiting("S1", 1, 101, "pair"));
                h.send(waiting("S2", 2, 102, "pair")); // S1 leaves it 1
            }
            if (bar == 2) h.send(waiting("R1", 5, 110, ""));
            if (bar == 3) h.send(waiting("R2", 5, 110, ""));
            if (bar < 1 || bar > 3) return;
            auto x = waiting("X", 6, 110, "pair");
            x.alert_message = "bar " + std::to_string(changes ? bar : 1);
            h.send(x);
        });
        host.play({100, 100, 101, 102, 110, 110});
        return host.sales(side(buy) + "beside rivals");
    };
    const std::string neighbours = "S1 1 at 101 note, S2 1 at 102 note, R1 5 at 110 note, ";
    // Before R2, as the second cut found it, with 6 - 1 - 1 = 4.
    expect(side(buy) + "beside rivals, the text stays", "sales are", sales(false),
           neighbours + "X 4 at 110 note, R2 5 at 110 note");
    // red before: the row above. Each call sends X to the back with all of its 6.
    expect(side(buy) + "beside rivals, the text changes on every bar", "sales are", sales(true),
           neighbours + "R2 5 at 110 note, X 6 at 110 note");
}

// Where no group has cut X, a changing alert text gives it the turn that a
// changing comment gives it.
void beside_a_rival_uncut(bool buy) {
    const auto sales = [&](bool alert) {
        std::string ids;
        Host host(buy, [&](Host& h, int bar) {
            if (bar == 0) h.open(20);
            if (bar < 1 || bar > 3) return;
            auto x = named("X", 6);
            x.limit = 110;
            (alert ? x.alert_message : x.comment) = "bar " + std::to_string(bar);
            h.send(x);
            auto rival = named("R", 5);
            rival.limit = 110;
            rival.group.clear();
            h.send(rival);
        });
        host.play({100, 100, 101, 102, 110, 110});
        host.sales(side(buy) + "beside a rival, no cut");
        for (int i = 0; i < host.trade_count(); ++i) ids += host.get_trade(i).exit_id + ' ';
        return ids;
    };
    const auto ids = sales(false);
    expect(side(buy) + "beside a rival, no cut", "the number of letters and spaces is", ids.size(), 4u);
    expect(side(buy) + "beside a rival, no cut", "the turns are", sales(true), ids);
}

// X is first at 110, just ahead of R. Only joining or leaving a group
// puts X behind R. Both orders have room for their full quantities.
void group_and_queue_place(bool buy) {
    const auto sales = [&](const std::string& row, bool before, bool after, bool changes) {
        Host host(buy, [&](Host& h, int bar) {
            if (bar == 0) h.open(20);
            if (bar < 1 || bar > 3) return;
            auto x = named("X", 6);
            x.limit = 110;
            const bool grouped = bar == 1 ? before : after;
            if (!grouped) x.group.clear();
            x.alert_message = "bar " + std::to_string(changes ? bar : 1);
            h.send(x);
            if (bar == 1) {
                auto rival = named("R", 5);
                rival.limit = 110;
                rival.group.clear();
                h.send(rival);
            }
        });
        host.play({100, 100, 101, 102, 110, 110});
        expect(row, "maker calls", host.alerts_made, (before ? 1 : 0) + (after ? 2 : 0));
        return host.sales(row);
    };
    for (const bool changes : {false, true}) {
        const auto row = side(buy) + (changes ? "different texts, " : "equal texts, ");
        for (const bool join : {true, false}) {
            const auto name = row + (join ? "join a group" : "leave a group");
            expect(name, "sales are", sales(name, !join, join, changes),
                   "R 5 at 110 note, X 6 at 110 note");
        }
    }
    const auto row = side(buy) + "no group";
    const auto fixed = sales(row, false, false, false);
    expect(row, "sales with one text", fixed, "X 6 at 110 note, R 5 at 110 note");
    expect(row, "sales with a new text each bar", sales(row, false, false, true), fixed);
}

// Generated calls with only the three leg comments can omit the maker.
void without_a_maker() {
    const auto sales = [](bool leg_comments) {
        Host host(true, [&](Host& h, int bar) {
            if (bar == 0) h.open(10);
            if (bar != 1) return;
            if (leg_comments)
                h.strategy_exit_with_leg_comments("Y", "L", 106, 94, none, none, none, 100,
                    "note", none, "pair", none, none, std::nullopt, std::nullopt, std::nullopt);
            else
                h.strategy_exit("Y", "L", 106, 94, none, none, none, 100, "note", none, "pair");
        });
        host.play({100, 100, 94, 94});
        return host.sales("without a maker");
    };
    const auto plain = sales(false);
    expect("plain exit", "the stop sells the whole lot", plain, "Y 10 at 94 note");
    expect("without a maker", "sales are", sales(true), plain);
}

// An exit that is sent with its entry waits for that fill. Its orders then show
// the comment, as those of any other exit do.
void sent_with_the_entry(bool buy) {
    Host host(buy, [](Host& h, int bar) {
        if (bar != 0) return;
        h.open(10);
        auto y = named("Y");
        y.limit = 106;
        y.stop = 94;
        y.alert_message = "first";
        h.send(y);
    });
    host.play({100, 100, 94, 94});
    const auto name = side(buy) + "sent with the entry";
    expect(name, "sales are", host.sales(name), "Y 10 at 94 note");
}

// A text with a price or a time in it is another one on every bar. The run
// keeps none of them. They would take 10 bytes a bar, that is 200,000 and
// 400,000 bytes, and the window for all texts has 65,536.
void another_text_on_every_bar() {
    for (const int bars : {20'000, 40'000}) {
        Host host(true, [](Host& h, int bar) {
            if (bar == 0) h.open(10);
            auto y = named("Y");
            y.stop = 90;
            y.alert_message = "bar " + std::to_string(100'000 + bar);
            h.send(y);
        });
        host.play(std::vector<double>(bars, 100.0));
        const auto name = std::to_string(bars) + " bars, another text on each";
        expect(name, "sales are", host.sales(name), "");
        expect(name, "bytes above the window are", host.bytes_above_the_window(), 0u);
    }
}

// The state of an exit that waits tells one alert text from another. The list
// shows the comment alone, in one row for a stop and a limit of the same units.
std::uint64_t waiting_state(const std::string& alert) {
    std::uint64_t state = 0;
    std::string listed;
    Host host(true, [&](Host& h, int bar) {
        if (bar == 0) h.open(10);
        if (bar != 1) return;
        auto y = named("Y");
        y.limit = 106;
        y.stop = 94;
        y.alert_message = alert;
        h.send(y);
        state = h.broker_state_hash();
        const auto& view = h.pending_intent_view();
        for (int i = 0; i < static_cast<int>(view.size()); ++i) {
            pf_pending_order_v1_t row{};
            if (view.copy_v1(i, &row) == 0) listed += std::string(row.comment) + ' ';
        }
    });
    host.play({100, 100, 100});
    expect("a waiting exit", "the run's error is", host.last_error(), "");
    expect("a waiting exit", "the list shows", listed, "note ");
    return state;
}

void state_tells_the_texts_apart() {
    const char* row = "a waiting exit";
    const auto first = waiting_state("first");
    expect(row, "the same text gives the same state:", waiting_state("first") == first, true);
    expect(row, "another text gives another state:", waiting_state("second") != first, true); // red before
    expect(row, "no text gives another state:", waiting_state("") != first, true);            // red before
}

// Only a text that is made goes through the check of a comment.
void text_that_is_not_utf8() {
    for (Text text : {&Exit::alert_message, &Exit::alert_profit, &Exit::alert_loss, &Exit::alert_trailing}) {
        for (const bool grouped : {true, false}) {
            Host host(true, [&](Host& h, int bar) {
                if (bar == 0) h.open(10);
                if (bar != 1) return;
                auto y = named("Y");
                if (!grouped) y.group.clear();
                y.stop = 94;
                y.*text = "\xff";
                h.send(y);
            });
            host.play({100, 100, 94, 94});
            if (grouped)
                expect("a text that is not UTF-8", "the failure is",
                       std::string(run_failure_code_of(host)) + ' ' + run_failure_args_of(host),
                       R"(strategy_value_invalid {"field":"exit.comment","reason":"invalid_unicode"})");
            else
                expect("no text to check", "the stop still fills", host.sales("no group"), "Y 10 at 94 note");
        }
    }
}
} // namespace

int main() {
    when_text_is_made();
    without_a_maker();
    for (const bool buy : {true, false}) {
        recorded_table(buy);
        text_of_a_leg(buy);
        text_of_the_other_leg(buy);
        beside_rivals(buy);
        beside_a_rival_uncut(buy);
        group_and_queue_place(buy);
        sent_with_the_entry(buy);
    }
    another_text_on_every_bar();
    state_tells_the_texts_apart();
    text_that_is_not_utf8();
    if (!failures) std::cout << "PASS\n";
    return failures ? 1 : 0;
}
