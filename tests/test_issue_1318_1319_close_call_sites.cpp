#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint64_t kCloseFirstSite = (11ULL << 32) | 5ULL;
constexpr std::uint64_t kEntryFirstSite = (12ULL << 32) | 5ULL;
constexpr std::uint64_t kFunctionSite = (21ULL << 32) | 9ULL;
constexpr std::uint64_t kDirectFirstSite = (31ULL << 32) | 5ULL;
constexpr std::uint64_t kDirectSecondSite = (32ULL << 32) | 5ULL;

enum class Calls { CloseThenEntry, EntryThenClose, SharedNoQty, SharedEmptyName, SharedQty, DirectQty };

class Host final : public source::PineStrategyHost {
public:
    Host(Calls calls, bool is_long) : calls_(calls), is_long_(is_long) {
        source::PineStrategyConfig cfg{};
        cfg.pyramiding = 2;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = false;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        cfg.initial_capital = 1000000.0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0: strategy_entry("A", is_long_, kNaN, kNaN, 2.0); break;
        case 1: strategy_entry("B", is_long_, kNaN, kNaN, 1.0); break;
        case 2: turn(); break;
        case 3: position_p3 = live_position_size(); break;
        case 4:
            strategy_cancel_all();
            strategy_close_all();
            break;
        }
    }

    double position_p3 = kNaN;

private:
    void close_it(const char* id, const char* comment, double qty = kNaN) {
        strategy_close(id, comment, qty, kNaN, false, kFunctionSite);
    }

    void turn() {
        switch (calls_) {
        case Calls::CloseThenEntry:
            strategy_close("A", "v4kA", kNaN, kNaN, false, kCloseFirstSite);
            strategy_entry("A", is_long_, kNaN, kNaN, 1.0, "v4eA");
            break;
        case Calls::EntryThenClose:
            strategy_entry("A", is_long_, kNaN, kNaN, 1.0, "v5eA");
            strategy_close("A", "v5kA", kNaN, kNaN, false, kEntryFirstSite);
            break;
        case Calls::SharedNoQty:
            close_it("A", "u3kA1");
            close_it("A", "u3kA2");
            break;
        case Calls::SharedEmptyName: // one written close, so one number. Without one these would be two orders.
            strategy_close("A", "named", 1.0, kNaN, false, 1);
            strategy_close("", "empty", kNaN, kNaN, false, 1);
            break;
        case Calls::SharedQty:
            close_it("A", "u4kA1", 1.0);
            close_it("A", "u4kA2", 1.0);
            break;
        case Calls::DirectQty:
            strategy_close("A", "u7kA1", 1.0, kNaN, false, kDirectFirstSite);
            strategy_close("A", "u7kA2", 1.0, kNaN, false, kDirectSecondSite);
            break;
        }
    }

    Calls calls_;
    bool is_long_;
};

struct ExpectedTrade {
    const char* entry_id;
    double qty;
    int entry_bar;
    int exit_bar;
    const char* exit_comment = nullptr;
};
struct Expected {
    double position_p3;  // long side; the short side is its negative
    std::size_t count;
    ExpectedTrade trades[3];
};

// measured on TradingView with owned scripts (2026-12-05)
constexpr Expected kCloseThenEntry = {
    2.0, 3, {{"A", 2.0, 1, 3, "v4kA"}, {"B", 1.0, 2, 5}, {"A", 1.0, 3, 5}},
};

// measured on TradingView with owned scripts (2026-12-05)
constexpr Expected kEntryThenClose = {
    1.0, 2, {{"A", 2.0, 1, 3, "v5kA"}, {"B", 1.0, 2, 5}},
};

// measured on TradingView with owned scripts (2026-12-05)
constexpr Expected kSharedNoQty = {
    2.0, 3, {{"A", 1.0, 1, 3, "u3kA2"}, {"A", 1.0, 1, 5}, {"B", 1.0, 2, 5}},
};

// docs/order-machine.md, rules 5c and 7: the second call corrects the first. It gets
// the least of its request, what its scope holds and what the position still shows:
// 2 of 3 units behind a first call for 1. They come from the lots of the first call.
constexpr Expected kSharedEmptyName = {
    1.0, 2, {{"A", 2.0, 1, 3, "empty"}, {"B", 1.0, 2, 5}},
};

struct Row {
    const char* name;
    Calls calls;
    const Expected* expected;
};

bool run_row(const Row& row, bool is_long) {
    constexpr std::int64_t start = 1704067200000LL, step = 900000LL;
    std::array<Bar, 7> bars{};
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        const double p = 200.0 + i;
        bars[i] = {p, p + 0.5, p - 0.5, p, 1000.0, start + i * step};
    }

    Host host(row.calls, is_long);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    const std::string name = std::string(row.name) + (is_long ? "_long" : "_short");
    const std::size_t count = host.closed_trade_count();
    bool ok = host.last_error().empty() && std::isfinite(host.position_p3);
    if (!ok) {
        std::printf("NOT COMPARED %s: expected a completed run through p3; error='%s' p3=%g\n",
                    name.c_str(), host.last_error().c_str(), host.position_p3);
    } else if (!row.expected) {
        std::printf("NOT COMPARED %s: no measured trade list supplied; got %zu trades, p3=%g\n",
                    name.c_str(), count, host.position_p3);
    } else {
        const Expected& expected = *row.expected;
        const double position = is_long ? expected.position_p3 : -expected.position_p3;
        ok = host.position_p3 == position && count == expected.count;
        if (count == expected.count) {
            for (std::size_t i = 0; i < count; ++i) {
                const Trade got = host.get_trade(static_cast<int>(i));
                const auto& want = expected.trades[i];
                if (got.entry_id != want.entry_id || got.is_long != is_long || got.qty != want.qty
                    || got.entry_bar_index != want.entry_bar || got.exit_bar_index != want.exit_bar
                    || (want.exit_comment && got.exit_comment != want.exit_comment))
                    ok = false;
            }
        }
        std::printf("%s %s: p3=%g (expected %g), trades=%zu (expected %zu)\n",
                    ok ? "PASS" : "FAIL", name.c_str(), host.position_p3, position,
                    count, expected.count);
        if (count != expected.count)
            std::printf("  NOT COMPARED %s trade fields: got %zu rows, expected %zu\n",
                        name.c_str(), count, expected.count);
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Trade got = host.get_trade(static_cast<int>(i));
        std::printf("  got[%zu]: entry=%s exit=%s side=%s qty=%g entry_bar=%d exit_bar=%d"
                    " exit_comment='%s'\n", i, got.entry_id.c_str(), got.exit_id.c_str(),
                    got.is_long ? "long" : "short", got.qty, got.entry_bar_index,
                    got.exit_bar_index, got.exit_comment.c_str());
    }
    return ok;
}
} // namespace

int main() {
    constexpr Row rows[] = {
        {"close_then_same_id_entry", Calls::CloseThenEntry, &kCloseThenEntry},
        {"same_id_entry_then_close", Calls::EntryThenClose, &kEntryThenClose},
        {"one_close_site_twice_no_qty", Calls::SharedNoQty, &kSharedNoQty},
        {"one_close_site_named_then_empty", Calls::SharedEmptyName, &kSharedEmptyName},
        {"one_close_site_twice_qty_one", Calls::SharedQty, nullptr},
        {"two_close_sites_qty_one", Calls::DirectQty, nullptr},
    };
    int status = 0;
    for (const auto& row : rows) {
        for (bool is_long : {true, false}) {
            if (!run_row(row, is_long)) status = 1;
        }
    }
    return status;
}
