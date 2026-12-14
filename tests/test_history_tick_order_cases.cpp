#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { ++failures; \
    std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr); } } while (false)

constexpr std::int64_t minute_ms = 60 * 1000;
using Fill = native_order::ExecutionAppliedEvent;

struct Client : PineStrategyHost {
    explicit Client(bool history_ticks, int pyramiding = 1) {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = history_ticks;
        config.varip_storage = PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        config.pyramiding = pyramiding;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    std::vector<double> quotes;
    std::vector<Fill> fills;
    std::vector<std::size_t> calculations_at_fill;
    std::function<void(Client&, std::size_t)> place;

    void on_native_applied_event(const Fill& fill, const NativeDecisionContext&) override {
        fills.push_back(fill);
        calculations_at_fill.push_back(quotes.size());
    }

    void on_source_bar(const Bar& bar) override {
        quotes.push_back(bar.close);
        place(*this, quotes.size());
    }

    void walk(const std::vector<Bar>& bars, const char* timeframe = "1") {
        run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe, false);
    }

    void enter(const char* id, bool is_long = true) {
        strategy_entry(id, is_long, na<double>(), na<double>(), 1);
    }
};

bool fill_at(const Fill& fill, const char* id, const Bar& bar,
             double price, double opened, double closed = 0) {
    return fill.request().label == id && fill.interval_open_ms() == bar.timestamp
        && fill.resolved_price == price
        && fill.opened_units == opened && fill.closed_units == closed;
}

bool fill_at(const Fill& fill, const char* id, const Bar& bar, NativePathPhase phase,
             double price, double opened, double closed = 0) {
    return fill_at(fill, id, bar, price, opened, closed) && fill.cursor.point.path_phase == phase;
}

void reversal_without_history_ticks() {
    const std::vector<Bar> bars{{100, 106, 90, 102, 10, 0},
                                {120, 130, 100, 125, 10, minute_ms},
                                {140, 155, 130, 145, 10, 2 * minute_ms}};
    Client client(false);
    // Not measured on TradingView: with history ticks off, the reversal fills at the next open.
    client.place = [](Client& c, std::size_t execution) {
        if (execution == 1) c.enter("long");
        if (execution == 2) c.enter("turn", false);
    };
    client.walk(bars);
    CHECK(client.last_error().empty());
    const std::vector<double> closes{102, 125, 145};
    CHECK(client.quotes == closes);
    CHECK(client.fills.size() == 2);
    if (client.fills.size() != 2) return;
    CHECK(fill_at(client.fills[0], "long", bars[1], NativePathPhase::Open, 120, 1));
    CHECK(fill_at(client.fills[1], "turn", bars[2], NativePathPhase::Open, 140, -1, 1));
}

void reentry_without_history_ticks() {
    const std::vector<Bar> bars{{100, 106, 90, 102, 10, 0},
                                {110, 120, 90, 105, 10, minute_ms},
                                {130, 140, 120, 125, 10, 2 * minute_ms},
                                {150, 160, 140, 155, 10, 3 * minute_ms}};
    Client client(false);
    // Not measured on TradingView: with history ticks off, the close and re-entry fill on successive opens.
    client.place = [](Client& c, std::size_t execution) {
        if (execution == 1 || execution == 3) c.enter("reentry");
        if (execution == 2) c.strategy_close("reentry");
    };
    client.walk(bars);
    CHECK(client.last_error().empty());
    const std::vector<double> closes{102, 105, 125, 155};
    CHECK(client.quotes == closes);
    CHECK(client.fills.size() == 3);
    if (client.fills.size() != 3) return;
    CHECK(fill_at(client.fills[0], "reentry", bars[1], NativePathPhase::Open, 110, 1));
    CHECK(fill_at(client.fills[1], "__close__reentry", bars[2], NativePathPhase::Open, 130, 0, 1));
    CHECK(fill_at(client.fills[2], "reentry", bars[3], NativePathPhase::Open, 150, 1));
}

void limit_without_history_ticks() {
    const std::vector<Bar> bars{{100, 106, 90, 102, 10, 0},
                                {103, 112, 101, 104, 10, minute_ms},
                                {99, 115, 99, 105, 10, 2 * minute_ms}};
    Client client(false, 4);
    client.set_syminfo_session("24x7");
    client.set_syminfo_timezone("UTC");
    // Not measured on TradingView: a limit placed at the close cannot use that bar's earlier low.
    client.place = [](Client& c, std::size_t execution) {
        if (execution == 1) c.strategy_entry("limit_open", true, 99, na<double>(), 1);
        if (execution == 2) c.strategy_entry("limit_high", true, 98, na<double>(), 1);
        if (execution == 3) c.strategy_entry("limit_low", true, 97, na<double>(), 1);
    };
    client.walk(bars);
    CHECK(client.last_error().empty());
    const std::vector<double> closes{102, 104, 105};
    CHECK(client.quotes == closes);
    CHECK(client.fills.size() == 1);
    if (client.fills.size() != 1) return;
    CHECK(fill_at(client.fills[0], "limit_open", bars[2], NativePathPhase::Open, 99, 1));
}

constexpr std::int64_t quarter_ms = 15 * minute_ms;
constexpr std::int64_t day_ms = 24 * 60 * minute_ms;
constexpr std::int64_t day_open = day_ms + 9 * 60 * minute_ms;
const std::vector<Bar> session_bars{{100, 110, 80, 105, 10, day_ms - quarter_ms},
                                   {120, 145, 110, 125, 10, day_ms},
                                   {140, 140, 140, 140, 10, day_open},
                                   {160, 170, 145, 165, 10, day_open + quarter_ms}};

void walk_session(Client& client) {
    client.set_syminfo_session("2345-0015,0900-0930");
    client.set_syminfo_timezone("UTC");
    client.place = [](Client& c, std::size_t execution) {
        // The final bar provides the next open for the preceding close.
        if (c.pine_bar_index() < 3) {
            const auto id = std::to_string(execution);
            c.enter(id.c_str());
        }
    };
    client.walk(session_bars, "15");
    CHECK(client.last_error().empty());
}

void check_session_fill(const Client& client, std::size_t order, std::size_t bar,
                        NativePathPhase phase, double price) {
    const auto id = std::to_string(order + 1);
    const auto& fill = client.fills[order];
    CHECK(fill_at(fill, id.c_str(), session_bars[bar], phase, price, 1));
    if (phase == NativePathPhase::Open) {
        CHECK(fill.effective_time_ms() == session_bars[bar].timestamp);
    }
}

void session_four_fills() {
    Client client(true, 16);
    walk_session(client);
    // Fills at the open, nearer extreme, far extreme and next open were measured on TradingView
    // with owned scripts (2026-12-01) on 15-minute bars. The flat bar after the break is invented.
    const std::vector<double> quotes{100, 110, 80, 105, 120, 110, 145, 125,
                                     140, 140, 140, 140, 160, 170, 145, 165};
    CHECK(client.quotes == quotes);
    CHECK(client.fills.size() == 12);
    if (client.fills.size() != 12) return;
    for (std::size_t bar = 0; bar < 3; ++bar) {
        const std::size_t first = 4 * bar;
        // The three prices can coincide. Each fill must precede the next calculation.
        for (std::size_t order = first; order < first + 3; ++order) {
            const auto id = std::to_string(order + 1);
            CHECK(client.calculations_at_fill[order] == order + 1);
            CHECK(fill_at(client.fills[order], id.c_str(), session_bars[bar], quotes[order], 1));
        }
        CHECK(client.fills[first].effective_time_ms() == session_bars[bar].timestamp);
        check_session_fill(client, first + 3, bar + 1, NativePathPhase::Open, session_bars[bar + 1].open);
    }
}

void session_without_history_ticks() {
    Client client(false, 16);
    walk_session(client);
    // Not measured on TradingView: with history ticks off, orders wait for the next traded open across the break.
    const std::vector<double> closes{105, 125, 140, 165};
    CHECK(client.quotes == closes);
    CHECK(client.fills.size() == 3);
    if (client.fills.size() != 3) return;
    for (std::size_t i = 0; i < client.fills.size(); ++i) {
        check_session_fill(client, i, i + 1, NativePathPhase::Open, session_bars[i + 1].open);
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string row = argv[1];
    if (row == "reversal_control") reversal_without_history_ticks();
    else if (row == "reentry_control") reentry_without_history_ticks();
    else if (row == "limit_control") limit_without_history_ticks();
    else if (row == "session_four_fills") session_four_fills();
    else if (row == "session_control") session_without_history_ticks();
    else return 2;
    return failures != 0;
}
