#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/report_sink.h>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {

using pineforge::BacktestEngine;
using pineforge::Bar;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

Bar make_bar(double high, std::int64_t timestamp) {
    Bar bar{};
    bar.open = 100.0;
    bar.high = high;
    bar.low = 99.0;
    bar.close = 100.0;
    bar.volume = 1000.0;
    bar.timestamp = timestamp;
    return bar;
}

class ExitIdStrategy final : public pineforge::source::PineStrategyHost {
public:
    explicit ExitIdStrategy(bool use_bracket) : use_bracket_(use_bracket) {
        configure_pine_strategy(pineforge::source::PineStrategyConfig{});
    }

    using PineStrategyHost::closed_trade_exit_id;
    using PineStrategyHost::closed_trade_exit_id_equals;

    std::string raw_exit_id(int idx) const { return BacktestEngine::closed_trade_exit_id(idx); }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("A", true, kNaN, kNaN, 1.0);
        } else if (bar_index_ == 1) {
            if (use_bracket_)
                strategy_exit("X1", "A", 110.0, kNaN);
            else
                strategy_close("A");
        }
    }

private:
    bool use_bracket_;
};

int failures = 0;

void check(bool ok, const char* expression, int line) {
    if (ok) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    ++failures;
}

#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr auto first = "Close entry(s) order strategy.close_0";
constexpr auto second = "Close entry(s) order strategy.close_1";
constexpr auto third = "Close entry(s) order strategy.close_2";
constexpr auto position = "Close position order";
constexpr auto close_b = "Close entry(s) order B";
constexpr auto literal = "__close__B";

struct Lot {
    const char* id;
    double units;
};

struct Sale {
    const char* entry;
    double units;
    const char* id;
    const char* comment;
    const char* raw;
    double price = 100;
};

struct Script final : pineforge::source::PineStrategyHost {
    using Calls = std::function<void(Script&)>;
    using PineStrategyHost::open_trade_entry_comment;
    using PineStrategyHost::closed_trade_entry_comment;
    using PineStrategyHost::closed_trade_entry_comment_equals;
    std::initializer_list<Lot> lots;
    const Calls& calls;
    std::initializer_list<Sale> expected;
    int line;
    bool read = false;

    Script(std::initializer_list<Lot> held, const Calls& send, std::initializer_list<Sale> sales,
           int where, bool by_id) : lots(held), calls(send), expected(sales), line(where) {
        pineforge::source::PineStrategyConfig config;
        config.pyramiding = 2;
        config.close_entries_rule_any = by_id;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void close_at(int number, const char* target, double units = kNaN, const char* text = "") {
        strategy_close(target, text, units, kNaN, false, number + 1);
    }

    void sell(const char* id, const char* text = "", const char* group = "", double price = 110) {
        strategy_order(id, false, 1, price, kNaN, group, *group ? 1 : 0, text);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            for (const auto& lot : lots)
                strategy_entry(lot.id, true, kNaN, kNaN, lot.units, "");
        } else if (pine_bar_index() == 1) {
            calls(*this);
        } else {
            read = true;
            if (trade_count() != static_cast<int>(expected.size())) {
                std::fprintf(stderr, "NOT COMPARED line %d: expected %zu trades, got %d\n",
                             line, expected.size(), trade_count());
                ++failures;
                return;
            }
            int i = 0;
            for (const auto& sale : expected) {
                check(closed_trade_entry_id(i) == sale.entry, "entry", line);
                check(closed_trade_size(i) == sale.units, "units", line);
                check(closed_trade_exit_price(i) == sale.price, "price", line);
                check(BacktestEngine::closed_trade_exit_id(i) == sale.raw, "raw id", line);
                check(closed_trade_exit_id(i) == sale.id, "exit id", line);
                check(closed_trade_exit_comment(i) == sale.comment, "exit comment", line);
                for (const auto* rhs : {sale.id, sale.comment, sale.raw, literal, close_b, position, ""}) {
                    check(closed_trade_exit_id_equals(i, rhs) == (std::string(sale.id) == rhs),
                          "id comparison", line);
                    check(closed_trade_exit_comment_equals(i, rhs) == (std::string(sale.comment) == rhs),
                          "comment comparison", line);
                }
                ++i;
            }
        }
    }
};

std::array<Bar, 3> close_bars() {
    const std::array<Bar, 3> bars{
        make_bar(101, 60000), make_bar(101, 120000), make_bar(120, 180000)
    };
    return bars;
}

void play(int line, std::initializer_list<Lot> lots, const Script::Calls& calls,
          std::initializer_list<Sale> expected, bool by_id = false) {
    const auto bars = close_bars();
    Script script(lots, calls, expected, line, by_id);
    script.run(bars.data(), static_cast<int>(bars.size()));
    check(script.last_error().empty(), "run", line);
    check(script.read, "last bar", line);
}

template<class Read>
void each_close(Read read) {
    const auto bars = close_bars();
    const std::initializer_list<Lot> held{{"B", 1}};
    const auto run = [&](const Script::Calls& calls, const Sale& sale, std::string_view order_id) {
        const std::initializer_list<Sale> sales{sale};
        Script script(held, calls, sales, __LINE__, false);
        read(script, sale, bars, order_id);
        CHECK(script.last_error().empty());
        CHECK(script.read);
    };
    run([](Script& s) { s.close_at(0, "B"); }, {"B", 1, close_b, close_b, literal}, first);
    run([](Script& s) { s.strategy_close_all(); }, {"B", 1, position, position, "__close__"}, position);
    run([](Script& s) { s.strategy_close(""); }, {"B", 1, position, position, "__pine_close_all"}, position);
    // The second written close can be the only one that runs.
    run([](Script& s) { s.close_at(1, "B", kNaN, "sold"); }, {"B", 1, close_b, "sold", literal}, second);
}

void report_exit_text() {
    each_close([](Script& script, const Sale& sale, const auto& bars, std::string_view) {
        script.run(bars.data(), static_cast<int>(bars.size()));
        auto* handle = static_cast<BacktestEngine*>(&script);
        const char* id = strategy_closed_trade_exit_id(handle, 0);
        const char* comment = strategy_closed_trade_exit_comment(handle, 0);
        CHECK(id && std::string_view(id) == sale.id);
        CHECK(comment && std::string_view(comment) == sale.comment);
    });
}

void stream_exit_text() {
    each_close([](Script& script, const Sale& sale, const auto& bars, std::string_view order_id) {
        CHECK(script.stream_begin(bars.data(), 2, "1", "1"));
        CHECK(script.stream_push_bar(bars.back()));
        CHECK(script.stream_order_actions_len() == 1);
        pf_stream_order_action_t action{};
        CHECK(strategy_stream_order_action_get(static_cast<BacktestEngine*>(&script), 0, &action) == 0);
        CHECK(!action.is_entry);
        CHECK(action.order_id && std::string_view(action.order_id) == order_id);
        CHECK(action.comment && std::string_view(action.comment) == sale.comment);
        CHECK(script.stream_end(false));
    });
}

void sink_exit_text() {
    each_close([](Script& script, const Sale& sale, const auto& bars, std::string_view) {
        int sockets[2];
        const int status = ::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets);
        if (status != 0) {
            std::fprintf(stderr, "NOT COMPARED socketpair: status %d/0, errno %d\n", status, errno);
            ++failures;
            return;
        }
        const pf_report_sink_fd_v1 sink{sizeof sink, 1, sockets[0], "close"};
        const int installed = script.set_report_sink_fd_v1(&sink);
        if (installed == 0) script.run(bars.data(), static_cast<int>(bars.size()));
        if (installed != 0 || !script.last_error().empty() || !script.read) {
            std::fprintf(stderr, "NOT COMPARED sink run for %s: setup %d/0, error '%s'/'', last bar %d/1\n",
                         sale.raw, installed, script.last_error().c_str(), static_cast<int>(script.read));
            ++failures;
            ::close(sockets[0]);
            ::close(sockets[1]);
            return;
        }
        pineforge::ReportC report{};
        script.fill_report(&report);
        BacktestEngine::free_report(&report);
        ::close(sockets[0]);
        std::string wire;
        char buffer[1024];
        for (;;) {
            const auto n = ::read(sockets[1], buffer, sizeof buffer);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                CHECK(n == 0);
                break;
            }
            wire.append(buffer, static_cast<std::size_t>(n));
        }
        ::close(sockets[1]);
        const std::string suffix = std::string(",\"") + sale.entry + "\",\"" + sale.id
                                 + "\",\"" + sale.comment + "\"]\n";
        CHECK(wire.find("[\"T\",1,") != std::string::npos);
        CHECK(wire.find(suffix) != std::string::npos);
        CHECK(wire.find(sale.raw) == std::string::npos);
    });
}

void empty_comments() {
    const std::initializer_list<Lot> held{{"E", 2}};
    const std::initializer_list<Sale> closed{{"E", 2, position, position, "__pine_close_all"}};
    const Script::Calls close = [](Script& s) { s.strategy_close(""); };
    Script script(held, close, closed, __LINE__, false);
    const auto bars = close_bars();
    if (!script.stream_begin(bars.data(), 1, "1", "1") || !script.stream_push_bar(bars[1])
        || script.stream_order_actions_len() != 1) {
        std::fprintf(stderr, "NOT COMPARED entry E: error '%s'/'', actions %d/1\n",
                     script.last_error().c_str(), script.stream_order_actions_len());
        ++failures;
        return;
    }
    const auto& entry = script.stream_order_action_at(0);
    CHECK(entry.is_entry && entry.order_id == "E" && entry.comment == "E");
    CHECK(script.open_trade_entry_comment(0) == "E");
    script.stream_order_actions_clear();
    if (!script.stream_push_bar(bars.back()) || script.trade_count() != 1
        || script.stream_order_actions_len() != 1) {
        std::fprintf(stderr, "NOT COMPARED close E: error '%s'/'', trades %d/1, actions %d/1\n",
                     script.last_error().c_str(), script.trade_count(), script.stream_order_actions_len());
        ++failures;
        return;
    }
    CHECK(script.read && script.live_position_size() == 0);
    const auto& exit = script.stream_order_action_at(0);
    CHECK(!exit.is_entry && exit.order_id == position && exit.comment == position);
    CHECK(script.closed_trade_entry_comment(0) == "E");
    CHECK(script.closed_trade_entry_comment_equals(0, "E"));
    auto* handle = static_cast<BacktestEngine*>(&script);
    const char* text = strategy_closed_trade_entry_comment(handle, 0);
    CHECK(text && std::string_view(text) == "E");
    CHECK(script.stream_end(false));

    const Script::Calls hold = [](Script&) {};
    Script open(held, hold, {}, __LINE__, false);
    open.run(bars.data(), static_cast<int>(bars.size()));
    if (!open.last_error().empty() || open.report_trade_count() != 1) {
        std::fprintf(stderr, "NOT COMPARED open E: error '%s'/'', report rows %d/1\n",
                     open.last_error().c_str(), open.report_trade_count());
        ++failures;
        return;
    }
    const char* marked = strategy_closed_trade_entry_comment(static_cast<BacktestEngine*>(&open), 0);
    CHECK(marked && std::string_view(marked) == "E");

    play(__LINE__, held, [](Script& s) { s.strategy_close("", "K"); },
         {{"E", 2, position, "K", "__pine_close_all"}});
    play(__LINE__, held, [](Script& s) {
        s.strategy_exit("X", "E", 110, kNaN, kNaN, kNaN, kNaN, kNaN, "");
    }, {{"E", 2, "X", "X", "X", 110}});
    play(__LINE__, held, [](Script& s) {
        s.strategy_exit_with_leg_comments("X", "E", 110, kNaN, kNaN, kNaN, kNaN, kNaN,
                                          "C", kNaN, "", kNaN, kNaN, "");
    }, {{"E", 2, "X", "C", "X", 110}});
}

void shared_order_names() {
    const Sale sold{"B", 1, close_b, "sold", literal};
    const Sale waiting{"B", 1, second, "first", second, 110};
    const Sale other{"B", 1, "U", "other", "U", 110};
    // Recorded on TradingView (2026-12-15): The close replaces the waiting order of its name.
    play(__LINE__, {{"B", 2}}, [](Script& s) {
        // Close zero is not called here.
        s.sell(second, "first");
        s.close_at(1, "B", 1, "sold");
    }, {sold});
    // Recorded on TradingView (2026-12-15): Only the repeated order with its new comment trades.
    play(__LINE__, {{"B", 2}}, [](Script& s) {
        s.sell(second, "first");
        s.close_at(1, "B", 1, "sold");
        s.sell(second, "second");
    }, {{"B", 1, second, "second", second, 110}});
    // Recorded on TradingView (2026-12-15): A group member sent after the close trades after it.
    play(__LINE__, {{"B", 2}}, [](Script& s) {
        s.sell(second, "first", "G", 150);
        s.close_at(1, "B", 1, "sold");
        s.sell("U", "other", "G");
    }, {sold, other});
    // Recorded on TradingView (2026-12-15): Replacing a member removes its waiting group too.
    play(__LINE__, {{"B", 2}}, [](Script& s) {
        s.sell(second, "first", "G", 150);
        s.sell("U", "other", "G");
        s.close_at(1, "B", 1, "sold");
    }, {sold});
    // Recorded on TradingView (2026-12-15): A close without units leaves its namesake working.
    play(__LINE__, {{"B", 2}}, [](Script& s) {
        s.sell(first, "first");
        s.close_at(0, "absent");
        s.close_at(1, "B", 1, "sold");
    }, {sold, {"B", 1, first, "first", first, 110}});
    const auto reverse = [](Script& s) {
        s.sell(second, "first");
        s.close_at(2, "B", 1, "sold");
        s.close_at(1, "absent");
        s.close_at(0, "absent");
    };
    // Recorded on TradingView (2026-12-15): Close two and the order named for close one both trade.
    play(__LINE__, {{"B", 2}}, reverse, {sold, waiting});
    // Recorded on TradingView (2026-12-15): Cancelling number one removes only the plain order.
    play(__LINE__, {{"B", 2}}, [&](Script& s) { reverse(s); s.strategy_cancel(second); }, {sold});
    // Recorded on TradingView (2026-12-15): Cancelling number two removes only the close.
    play(__LINE__, {{"B", 2}}, [&](Script& s) { reverse(s); s.strategy_cancel(third); }, {waiting});
}

void written_order() {
    const std::initializer_list<Lot> lots{{"X", 1}, {"Y", 1}};
    const Sale x{"X", 1, "Close entry(s) order X", "x", "__close__X"};
    const Sale y{"Y", 1, "Close entry(s) order Y", "y", "__close__Y"};
    const auto both = [](Script& s) {
        s.close_at(2, "X", kNaN, "x");
        s.close_at(1, "Y", kNaN, "y");
    };
    // Recorded on TradingView (2026-12-15): Cancelling the first call made leaves Y.
    play(__LINE__, lots, [&](Script& s) { both(s); s.strategy_cancel(third); }, {y}, true);
    // Recorded on TradingView (2026-12-15): Cancelling the second call made leaves X.
    play(__LINE__, lots, [&](Script& s) { both(s); s.strategy_cancel(second); }, {x}, true);
    // Recorded on TradingView (2026-12-15): Two uncalled closes keep their places before X.
    play(__LINE__, lots, [](Script& s) {
        s.close_at(2, "X", kNaN, "x");
        s.strategy_cancel(first);
    }, {x}, true);
    // Recorded on TradingView (2026-12-15): Cancelling number zero reaches the first written close.
    play(__LINE__, lots, [](Script& s) {
        s.close_at(0, "X", kNaN, "x");
        s.strategy_cancel(first);
    }, {}, true);
    // Recorded on TradingView (2026-12-15): Cancelling number one leaves number zero to trade.
    play(__LINE__, lots, [](Script& s) {
        s.close_at(0, "X", kNaN, "x");
        s.strategy_cancel(second);
    }, {x}, true);
}

void empty_target() {
    const std::initializer_list<Lot> lots{{"X", 1}, {"Y", 2}};
    const Sale x{"X", 1, position, position, "__pine_close_all"};
    const Sale y{"Y", 2, position, position, "__pine_close_all"};
    // Recorded on TradingView (2026-12-15): An empty target closes every lot.
    play(__LINE__, lots, [](Script& s) { s.close_at(1, ""); }, {x, y});
    // Recorded on TradingView (2026-12-15): One unit comes from the oldest lot.
    play(__LINE__, lots, [](Script& s) { s.close_at(1, "", 1); }, {x});
    // Cancelling the displayed name leaves both lots to close.
    play(__LINE__, lots, [](Script& s) { s.close_at(1, ""); s.strategy_cancel(position); }, {x, y});
    // Only the written number cancels the close of all three units.
    play(__LINE__, lots, [](Script& s) {
        const double held = s.live_position_size();
        check(held == 3, ("NOT COMPARED: expected 3 units, got " + std::to_string(held)).c_str(),
              __LINE__);
        s.close_at(1, "");
        s.strategy_cancel(second);
    }, {});
    // Recorded on TradingView (2026-12-15): Cancelling an unused number leaves the partial close.
    play(__LINE__, lots, [](Script& s) { s.close_at(1, "", 1); s.strategy_cancel(first); }, {x});
    // Recorded on TradingView (2026-12-15): Cancelling its own number stops the partial close.
    play(__LINE__, lots, [](Script& s) { s.close_at(1, "", 1); s.strategy_cancel(second); }, {});
    // The sized close also uses its number.
    play(__LINE__, lots, [](Script& s) { s.close_at(1, "", 1); s.strategy_cancel(position); }, {x});
}

void exit_text() {
    const std::initializer_list<Lot> lots{{"B", 1}};
    const Sale named{"B", 1, close_b, close_b, literal};
    // Recorded on TradingView (2026-12-15): A close without a comment reads its displayed id twice.
    play(__LINE__, lots, [](Script& s) { s.close_at(0, "B"); }, {named});
    // Recorded on TradingView (2026-12-15): A close accepts its own displayed id as a comment.
    play(__LINE__, lots, [](Script& s) { s.close_at(0, "B", kNaN, close_b); }, {named});
    // Recorded on TradingView (2026-12-15): An order, an exit and an entry keep the written close name.
    // Recorded on TradingView (2026-12-15): All three also keep the literal comment __close__B.
    for (const auto* text : {close_b, literal}) {
        play(__LINE__, lots, [=](Script& s) { s.sell("order", text); },
             {{"B", 1, "order", text, "order", 110}});
        play(__LINE__, lots, [=](Script& s) {
            s.strategy_exit("exit", "B", 110, kNaN, kNaN, kNaN, kNaN, kNaN, text);
        }, {{"B", 1, "exit", text, "exit", 110}});
        play(__LINE__, lots, [=](Script& s) { s.strategy_entry("entry", false, kNaN, kNaN, 1, text); },
             {{"B", 1, "entry", text, "entry"}});
    }
    // Recorded on TradingView (2026-12-15): A plain order keeps each spelling of the position comment.
    for (const auto* text : {"__close__", "__pine_close_all", position})
        play(__LINE__, lots, [=](Script& s) { s.sell("order", text); },
             {{"B", 1, "order", text, "order", 110}});
    // Recorded on TradingView (2026-12-15): A close of the position uses its name for both fields.
    play(__LINE__, lots, [](Script& s) { s.strategy_close(""); },
         {{"B", 1, position, position, "__pine_close_all"}});
    play(__LINE__, lots, [](Script& s) { s.strategy_close_all(); },
         {{"B", 1, position, position, "__close__"}});
    // Recorded on TradingView (2026-12-15): A plain order or exit without a comment reads its own id.
    for (const auto* id : {"ordinary", literal, "__close__", "__pine_close_all"}) {
        const Sale own{"B", 1, id, id, id, 110};
        play(__LINE__, lots, [=](Script& s) { s.sell(id); }, {own});
        play(__LINE__, lots, [=](Script& s) { s.strategy_exit(id, "B", 110, kNaN); }, {own});
    }
    // The same sender distinction applies when the entry turns the position.
    play(__LINE__, lots, [](Script& s) { s.strategy_entry(literal, false, kNaN, kNaN, 1); },
         {{"B", 1, literal, literal, literal}});
    play(__LINE__, lots, [](Script& s) { s.close_at(0, "B", kNaN, literal); },
         {{"B", 1, close_b, literal, literal}});
}

}  // namespace

int main() {
    report_exit_text();
    stream_exit_text();
    sink_exit_text();
    empty_comments();
    shared_order_names();
    written_order();
    empty_target();
    exit_text();

    const std::array<Bar, 3> bars{
        make_bar(101.0, 1000), make_bar(101.0, 2000), make_bar(111.0, 3000)
    };

    ExitIdStrategy close(false);
    close.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(close.trade_count() == 1);
    CHECK(close.closed_trade_exit_id(0) == "Close entry(s) order A");
    CHECK(close.closed_trade_exit_id_equals(0, "Close entry(s) order A"));
    CHECK(!close.closed_trade_exit_id_equals(0, "__close__A"));
    CHECK(close.raw_exit_id(0) == "__close__A");

    ExitIdStrategy bracket(true);
    bracket.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(bracket.trade_count() == 1);
    CHECK(bracket.closed_trade_exit_id(0) == "X1");
    CHECK(bracket.closed_trade_exit_id_equals(0, "X1"));

    return failures == 0 ? 0 : 1;
}
