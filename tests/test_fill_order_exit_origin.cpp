// A pending row's created side and cycle (created_position_side and
// created_position_cycle_seq, native-only fields of the native mirror) name
// the position the order machine's book shows at the call that made the row:
// the held lots after the plays of the calculation's earlier market calls, in
// call order (fold54b; engine issues #1652 and #1653, Refs #1645).
// The series is made up: every bar is 100/101/99/100, one minute apart; no
// symbol and no copied data. Each row holds one lot from the next open, makes
// its calls on the last bar, and is read after the run, so nothing fills after
// those calls. The public row encodes a side as PositionSide: LONG 1, SHORT 2.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double above = 150; // the series never reaches it
constexpr double below = 50;  // the series never reaches it

enum class Case { One, Two, Three, Four, Five, OneThenLong, CallRecords, OrderAfterTurn };

// A pending row and the position it must name. `later` counts cycles after
// the held cycle c. The held lot is the run's only opening, so the host's next
// cycle n is c + 1 (src/engine_orders.cpp:304): n is c + 1, n + 1 is c + 2.
struct Expect {
    const char* id;
    PositionSide side;
    std::int64_t later;
};

class Script final : public source::PineStrategyHost {
public:
    Script(Case test, int last) : test_(test), last_(last) {
        source::PineStrategyConfig cfg;
        cfg.pyramiding = 4;
        cfg.margin_long = cfg.margin_short = 0;
        configure_pine_strategy(cfg);
        set_syminfo_mintick(1);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_metadata("qty_step", 1.0);
    }

    bool held_long() const { return test_ != Case::Four && test_ != Case::Five; }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        // One lot held from the next open: a long "L0", or a short "S0" in rows 4 and 5.
        if (bar == 0) market_entry(held_long() ? "L0" : "S0", held_long());
        // A record made in an earlier calculation: a resting buy that never fills.
        if (test_ == Case::CallRecords && bar == 1) strategy_order("R", true, 1, below);
        if (bar != last_) return;
        held_cycle = position_cycle_seq();
        held_size = live_position_size();
        // The row's one calculation.
        switch (test_) {
        case Case::One:
        case Case::CallRecords:
            market_entry("S", false);
            strategy_exit("SX", "S", missing, above);
            break;
        case Case::Two:
            market_entry("S", false);
            market_entry("L", true);
            strategy_exit("LX", "L", missing, below);
            break;
        case Case::Three:
            written_close("L0", 1);
            market_entry("S", false);
            written_close("S", 2);
            market_entry("L", true);
            strategy_exit("LX", "L", missing, below);
            break;
        case Case::Four:
            market_entry("L", true);
            market_entry("S", false);
            strategy_exit("SX", "S", missing, above);
            break;
        case Case::Five:
            written_close("S0", 1);
            market_entry("L", true);
            written_close("L", 2);
            market_entry("S", false);
            strategy_exit("SX", "S", missing, above);
            break;
        case Case::OneThenLong:
            market_entry("S", false);
            strategy_exit("SX", "S", missing, above);
            market_entry("L", true);
            break;
        case Case::OrderAfterTurn:
            market_entry("S", false);
            strategy_order("B", true, 1, below);
            break;
        }
    }

    std::int64_t held_cycle = -1;
    double held_size = 0;

private:
    // A market entry of one lot.
    void market_entry(const char* id, bool is_long) {
        strategy_entry(id, is_long, missing, missing, 1);
    }
    // Two written closes in one calculation: each takes its own place, from one.
    void written_close(const char* id, std::uint64_t place) {
        strategy_close(id, {}, missing, missing, false, place);
    }

    Case test_;
    int last_;
};

int compare_rows(const char* name, Case test, const std::vector<Expect>& wants) {
    const std::array<Bar, 3> bars{{
        {100, 101, 99, 100, 10, 0}, {100, 101, 99, 100, 10, 60000},
        {100, 101, 99, 100, 10, 120000}
    }};
    const int last = test == Case::CallRecords ? 2 : 1;
    Script host(test, last);
    host.run(bars.data(), last + 1, "1", "1");
    if (!host.last_error().empty() || host.last_run_status() != 0) {
        std::fprintf(stderr, "NOT COMPARED %s: expected a completed run; status %d, error %s\n",
                     name, host.last_run_status(), host.last_error().c_str());
        return 1;
    }
    const double held = host.held_long() ? 1 : -1;
    if (host.held_size != held || host.held_cycle <= 0) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %g held in a cycle above 0, got %g in cycle %lld\n",
                     name, held, host.held_size, static_cast<long long>(host.held_cycle));
        return 1;
    }
    const auto& view = host.pending_intent_view();
    int status = 0;
    for (const auto& want : wants) {
        pf_pending_order_v1_t found{};
        int count = 0;
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            if (view.copy_v1(i, &row) != 0) {
                std::fprintf(stderr, "NOT COMPARED %s: pending row %d is unreadable\n", name, i);
                return 1;
            }
            if (std::strcmp(row.id, want.id) != 0) continue;
            found = row;
            ++count;
        }
        if (count != 1) {
            std::fprintf(stderr, "NOT COMPARED %s: expected one pending row %s, got %d\n",
                         name, want.id, count);
            status = 1;
            continue;
        }
        const std::int64_t cycle = host.held_cycle + want.later;
        if (found.created_position_side != static_cast<std::int32_t>(want.side)
            || found.created_position_cycle_seq != cycle) {
            std::fprintf(stderr,
                         "FAIL %s: %s names side %d cycle %lld, expected side %d cycle %lld (held cycle %lld)\n",
                         name, want.id, static_cast<int>(found.created_position_side),
                         static_cast<long long>(found.created_position_cycle_seq),
                         static_cast<int>(want.side), static_cast<long long>(cycle),
                         static_cast<long long>(host.held_cycle));
            status = 1;
        }
    }
    return status;
}
}  // namespace

int main() {
    using Side = pineforge::PositionSide;
    int status = 0;
    // Each row wants the book at the call: the held lots after the plays of the
    // calculation's earlier market calls, a new position at every open from
    // flat and at every turn (fold54b).
    // Row 1 (fold54b): S sells 1 + 1, closes L0 and opens a short (n)
    // in the book before SX's call. SX: short, c + 1.
    status |= compare_rows("row 1", Case::One, {{"SX", Side::SHORT, 1}});
    // Row 2 (fold54b): S turns the book short (n), then L buys 1 + 1
    // and turns it long (n + 1). LX: long, c + 2.
    status |= compare_rows("row 2", Case::Two, {{"LX", Side::LONG, 2}});
    // Row 3 (fold54b): close "L0" leaves the book flat, S opens a
    // short (n), close "S" has no open lot to take, L buys 1 + 1 and turns the
    // book long (n + 1). LX: long, c + 2.
    status |= compare_rows("row 3", Case::Three, {{"LX", Side::LONG, 2}});
    // Row 4 (fold54b): L turns the held short long (n), then S turns
    // the book short (n + 1). SX: short, c + 2.
    status |= compare_rows("row 4", Case::Four, {{"SX", Side::SHORT, 2}});
    // Row 5 (fold54b): close "S0" leaves the book flat, L opens a long
    // (n), close "L" has no open lot to take, S sells 1 + 1 and turns the book
    // short (n + 1). SX: short, c + 2.
    status |= compare_rows("row 5", Case::Five, {{"SX", Side::SHORT, 2}});
    // Row 1, then a long entry after SX (fold54b): at SX's call the
    // book is S's short (n); the later L does not reach back. SX: short, c + 1.
    status |= compare_rows("row 1 then a long entry", Case::OneThenLong, {{"SX", Side::SHORT, 1}});
    // A plain order after the turn (#1640): S sells 1 + 1, closes L0 and opens
    // a short (n) in the book before B's call; B is a resting buy that never
    // fills. Source: derived: rules :30, :37, :75, :94 (the book at the call
    // holds the calculation's earlier market calls as played; a priced call is
    // never played). B: short, c + 1.
    status |= compare_rows("plain order after a turn", Case::OrderAfterTurn, {{"B", Side::SHORT, 1}});
    // R, made in an earlier calculation, is a resting limit that is never
    // played: long, c. SX (fold54b): S turns L0 into a short of one
    // (n) before SX's call: short, c + 1.
    status |= compare_rows("call records", Case::CallRecords,
                           {{"R", Side::LONG, 0}, {"SX", Side::SHORT, 1}});
    // The call record of S, the market entry made in the same calculation as SX,
    // is not pinned: fold54b leaves undecided which side of its own play
    // an order's record names.
    return status;
}
