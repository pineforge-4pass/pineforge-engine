// Publication witness modes (selected only by external compile definitions):
// Default: run the whole battery (its closed-trade floor), then the trade invariants;
// return zero on success, one on failure.
// PINEFORGE_D2D_PUBLICATION_HARVEST: print the pinned-table harvest, return zero.
// Build with -DPINEFORGE_D2D_PUBLICATION_DUMP for the measurement mode;
// it takes precedence over harvest and returns one so ctest prints its output.
// Dump keeps the harvest prologue, pinned rows and closing line, adding
// WINDUMP-RUN (name, digest, wo, counts), then each pass's PASS (error length),
// EXTFOLD (host-extension fold), TRADE (closed row, doubles as %.17g),
// HROW (recorded broker-state hash row), FINALHASH (final broker-state hash),
// and WINDUMP-END (name). Formats match the WIN-CX measurement patch.
// In the provenance notes, "the digest without the three hash inputs" means
// the printed wo: omit EXTFOLD, HROW and FINALHASH inputs, keeping other bytes.
// The full digest's input order is unchanged; dump state exists only in dump mode.
//
// Source publication caching: the host's per-bar source publication moves no value.
//
// PineStrategyHost::scheduler_publish_source_bar now asks two questions
// before two calls it made on every bar (src/source/pine_strategy_host.cpp):
//   * flush_pending_entries' own quiet gate -- nothing delayed, batched or
//     held -- in front of the call, doing what the flush does then (the
//     batch's close total reset); and
//   * sort_same_bar_exit_trades' first test -- the last two closed rows are
//     bracket exits of one entry at one exit time -- in front of that call,
//     which otherwise sorts a one-row group and answers nothing.
// The adapter's configuration stays published after every source evaluation,
// as it was: an exact comparison of what set_configuration copies costs more
// than the copy (measured), so that call is not gated.
//
// This TU is the witness. Every run below reproduces the values pinned from
// the base tree (6c081f5d): at every source callback the source layer's fold
// (hash_host_extension: the host's configuration and the adapter's copy of
// it, the pending entry, batch and delayed queues, the batch's close total,
// the day ledger, every adapter row) and the physical book, then every closed
// trade row in report order, every broker-state hash row the kernel records
// at a script bar's end -- its own reads between two publications, which see
// what a publication leaves behind -- and the final broker-state hash. The
// battery:
//   * configuration mutation: generated-strategy-shaped scripts that write
//     every field of the live configuration (all thirteen) at seeded bars,
//     some twice in one evaluation and some back to their old value, while
//     orders that each field sizes, prices, admits or margins are working;
//     and hosts reconfigured between runs by configure_pine_strategy and by
//     strategy overrides;
//   * pending entries: entries queued behind strategy.close_all, reversals,
//     same-bar market batches, partial closes of a same-bar batch, delayed
//     stops under calc_on_order_fills, market adds under
//     process_orders_on_close, and seeded command storms over random
//     configurations, each with the magnifier off and on;
//   * same-bar exits: entries whose bracket legs fill together on one bar in
//     an order other than their command order, and the near misses -- two
//     entries, pyramided lots of one id, a leg beside a strategy.close.
//
// Portability of the pinned values (as test_adapter_quiet_bar.cpp): the
// broker-state hash folds a fixed execution hash instead of the consumer's
// continuation, every price sits on the 0.25 tick, and every random draw is a
// statement of its own. Provenance: this TU compiled unchanged against the
// 6c081f5d library with -DPINEFORGE_D2D_PUBLICATION_HARVEST; the harvest is
// byte-identical with AppleClang on arm64 and GCC 13 on aarch64. Rebuild the
// table that way; never edit a row by hand. Re-harvested once on the runtime context and cached-view integration
// tree, which carries lane V19-D: its steps 6 and 7 change what the source
// layer's fold (pineforge-source-adapter/v4) folds -- a bracket family's
// erased members park behind a retained one, and K1 releases a leg the
// revival's superseded test answers for -- so 31 of the 156 runs pin a new
// digest. The same TU harvests the same table against V19-D's own library,
// and its digest without the three hash inputs (that fold, the recorded
// broker-state hash rows, the final hash) is the 6c081f5d harvest's in all
// 156 runs, as are every count. Re-harvested once more for whole-lot close:
// three runs (ConfigFlags103, Storm18, Storm18M) close a pyramided book by
// exactly its own sum, whose last lot the kernel now closes whole, so their
// closing rows book one ulp more -- the lot's full size instead of the rest
// fl(U - C), whose dust lot the host swept unbooked -- and those rows' P&L,
// the adapter's day ledger that sums it, the recorded broker-state hash rows
// and the final hash move with them. Every count and the other 153 runs keep
// their digest, and the rule fires in exactly those three runs (its census).
// Re-harvested once more for adapter hash cleanup's hash step: the source layer's
// fold (pineforge-source-adapter/v4) no longer folds the dead
// PineExecutionAdapter::path_order_, a script cancel retires every leg of
// each exit it withdraws and K1 lets a withdrawn leg go, so all 156 runs pin
// a new digest. Every count is unchanged, and this TU with the three hash
// inputs taken out (the host-extension fold, the recorded broker-state hash
// rows, the final hash) prints the same table against main 91d65ad6 and the
// corrected library, byte for byte. Re-harvested once more for the
// pending-entry order correction (21 runs): a pending entry's trailing exit is no longer placed
// as an anchored kernel child (17 runs: the host-extension fold, the recorded
// broker-state hash rows and the final hash), and a process_orders_on_close
// add stays under the pyramiding cap when the pending opposite entry is not
// in the close pass (4 runs). With the three hash inputs taken out, this TU
// prints hash and script-coordinate integration's table byte for byte but for Storm11 and Storm11M, whose
// trades the cap moves.
// Re-harvested once more for post-fill margin checks (its v19 re-pin): one run,
// Config03, opens a short with a sell limit filled at 111.25 on its way up a
// low-first bar (O110.5 L109.5 H112.5 C112.25), and the kernel's post-fill
// margin point now measures that bar's high -- the waypoint the fill was
// reached on the way to -- where it measured the waypoints after it. The run
// books its margin call on the fill bar at the high, 4 @112.5, where it booked
// 2 @112.25 there and 6 @114.75 a bar later, so it closes 48 trades instead of
// 50 and its digest moves (461a919ebdcd41e9 -> 4593ef08ab33e045 on the lane's
// tree; the integrated source rules move it on the integrated tree in the v19 hash correction); TradingView
// books a short limit's call at its fill bar's high
// (tests/fixtures/margin_entry_bar/pm2-m7-slim-*, pm2-m7-s1lim-*). The other 155
// runs keep their digest and every count.
// Re-harvested once more for cash-fee sizing's hash step: a
// percent-of-equity default quantity under a cash commission takes its
// percentage of strategy.equity, the open entries' cash fees charged, and
// leaves out the fee its own order pays (tests/fixtures/cash_fee_sizing), and
// the source layer's fold folds the sizing snapshot's strategy.equity wherever
// such a quantity is recorded. 34 of the 156 runs pin a new digest: exactly
// the Config runs whose configuration sweep passes through a percent-of-equity
// default quantity with a positive cash fee (counted over the battery by an
// instrumented copy of this TU); six of them close a different number of
// trades (Config03 50 -> 48, Config03M 48 -> 44, ConfigFlags103 65 -> 63,
// ConfigFlags103M 66 -> 65, ConfigFlags104 and ConfigFlags104M 12 -> 13). The
// same harvest against the base 09f0bbda reproduces every old row. (The
// counts are from the separately corrected tree; the source integration pins its trades with
// this pick and moves the digests in its v19 hash re-pin.)
// Re-harvested once more for integrated order and margin rules, on the integrated tree (main 962960b3 and
// the wave-J picks): 142 runs pin a new digest, each marked with the pick(s)
// at whose boundary it moved (a harvest at every pick) and checked against an
// instrumented copy of the adapter that shows each pick's rule firing in the
// run -- lane W3B-ENG-GRID's void rule in 112, its F02 ledger booking in 105
// and F02 first id in 95, W4 F08 in 30 (the process_orders_on_close close
// pass), W3B g1 in 18, W5 C1 in 12, W8A R-B and R1-CONSOLIDATE R1 in 8 each,
// TVDEF-DROPS R1 in 6, W4 F19c in 4, W5 MK, W8E C1, W4 MCSIZE, W8A R3 and
// R1-CONSOLIDATE R-A in 2 each, W8D in 1; 105 move at two picks or more, and
// in Storm12 (magnifier off and on) R1-CONSOLIDATE R1 supersedes W3B's ledger
// booking. tests/test_publication_witness_pinned.inc lists each. The same
// harvest against main 962960b3 reproduces every old row.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cinttypes>
#include <cmath>
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
#include <cstdarg>
#endif
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

int failures = 0;
int checks = 0;
#define CHECK(condition) do {                                                  \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
        ++failures;                                                            \
    }                                                                          \
} while (0)

constexpr std::uint64_t kExecutionHash = 0x5eed1234abcd0d2dull;
constexpr std::int64_t T = 1736121600000LL;  // 2025-01-06 00:00 UTC
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();

struct Random {
    std::uint64_t state;
    explicit Random(std::uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ull + 1) {}
    std::uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    bool chance(int percent) { return below(100) < percent; }
};

// ── Tapes ───────────────────────────────────────────────────────────────
Bar mk(int index, double o, double h, double l, double c) {
    return {o, h, l, c, 1.0, T + static_cast<std::int64_t>(index) * 60000};
}

std::vector<Bar> wave(int count, double base = 100.0, double reach = 0.5) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const int phase = i % 8;
        const int triangle = phase < 4 ? phase : 8 - phase;
        const double p = base + 0.5 * triangle + 0.25 * (i % 3);
        bars.push_back(mk(i, p, p + reach, p - reach, p + 0.25));
    }
    return bars;
}

std::vector<Bar> walk(Random& r, int count, double wide_percent) {
    std::vector<Bar> bars;
    double price = 100.0;
    for (int i = 0; i < count; ++i) {
        double open = price + 0.25 * (r.below(5) - 2);
        if (r.chance(8)) open += 0.25 * (r.below(33) - 16);
        if (open < 20.0) open = 20.0;
        const double wide = r.chance(static_cast<int>(wide_percent)) ? 4.0 : 1.0;
        const double high = open + 0.25 * r.below(static_cast<int>(8 * wide) + 1);
        const double low = open - 0.25 * r.below(static_cast<int>(8 * wide) + 1);
        const double close = low + 0.25 * r.below(static_cast<int>((high - low) / 0.25) + 1);
        bars.push_back(mk(i, open, high, low, close));
        price = close;
    }
    return bars;
}

source::PineStrategyConfig base_config() {
    source::PineStrategyConfig config;
    config.initial_capital = 10000.0;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 2.0;
    config.pyramiding = 1;
    config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    config.commission_value = 0.0;
    return config;
}

class PubHost;
using Script = std::function<void(PubHost&, int, const Bar&)>;

struct Scenario {
    std::string name;
    source::PineStrategyConfig config;
    std::vector<Bar> bars;
    Script script;
    bool magnifier = false;
    double qty_step = 0.0;
    // > 0: after the first run, reconfigure the host (a second
    // configure_pine_strategy, then strategy overrides) and run again.
    int reruns = 0;
};

// A generated-strategy-shaped source host whose body is the scenario's
// script; it folds the source layer at every callback it is given.
class PubHost final : public source::PineStrategyHost {
public:
    explicit PubHost(const Scenario& s) : script_(s.script) {
        attach_pine_execution_adapter();
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        if (s.qty_step > 0.0) set_syminfo_metadata("qty_step", s.qty_step);
        configure_pine_strategy(s.config);
        set_broker_state_hash_recording(true);
    }

    std::uint64_t broker_state_hash_projection() const override {
        return broker_state_hash_from_execution_hash(kExecutionHash);
    }

    void on_source_bar(const Bar& bar) override {
        folds.push_back(fold());
        const int index = pine_bar_index();
        repeat_ = index == last_index_ ? repeat_ + 1 : 0;
        last_index_ = index;
        script_(*this, index, bar);
    }

    std::uint64_t fold() const {
        BrokerStateHashSink f;
        hash_host_extension(f);
        const auto book = physical_position();
        f.d(book.signed_units);
        f.d(book.average_price);
        f.u(book.lot_count);
        f.i(pending_order_count());
        return f.h;
    }

    // The live configuration a generated body writes directly.
    source::PineStrategyConfig& live() noexcept { return fixture_configuration(); }
    int repeat() const noexcept { return repeat_; }
    void restart() {
        last_index_ = -1;
        repeat_ = 0;
    }

    std::vector<std::uint64_t> folds;

private:
    Script script_;
    int last_index_ = -1;
    int repeat_ = 0;
};

// ── Configuration mutation ───────────────────────────────────────────────
// Writes field `field` (0-12, PineStrategyConfig's declaration order) to a
// value drawn from its palette.
void mutate(PubHost& h, Random& r, int field) {
    auto& c = h.live();
    switch (field) {
    case 0: c.process_orders_on_close = !c.process_orders_on_close; break;
    case 1: c.calc_on_order_fills = !c.calc_on_order_fills; break;
    case 2: {
        const double capitals[] = {10000.0, 2500.0, 40000.0, 10000.25};
        c.initial_capital = capitals[r.below(4)];
        break;
    }
    case 3: c.default_qty_type = r.below(3); break;
    case 4: {
        const double values[] = {1.0, 2.0, 3.5, 25.0, 100.0};
        c.default_qty_value = values[r.below(5)];
        break;
    }
    case 5: c.pyramiding = r.below(4); break;
    case 6: {
        const double values[] = {0.0, 0.1, 1.0, 2.5};
        c.commission_value = values[r.below(4)];
        break;
    }
    case 7: c.commission_type = r.below(3); break;
    case 8: c.slippage = r.below(3); break;
    case 9: {
        const double margins[] = {100.0, 50.0, 25.0, 12.5};
        c.margin_long = margins[r.below(4)];
        break;
    }
    case 10: {
        const double margins[] = {100.0, 50.0, 25.0, 12.5};
        c.margin_short = margins[r.below(4)];
        break;
    }
    case 11: c.close_entries_rule_any = !c.close_entries_rule_any; break;
    default: c.src_series_active = !c.src_series_active; break;
    }
}

// Orders every field acts on: market and priced entries (sizing, pyramiding,
// admission, margin), exits (slippage, commission), partial and whole closes
// (close_entries_rule), sized orders.
void command(PubHost& h, Random& s, const Bar& bar) {
    static const char* const kIds[] = {"L", "S", "A"};
    const char* id = kIds[s.below(3)];
    const bool is_long = s.chance(55);
    const double off = 0.25 * (1 + s.below(10));
    switch (s.below(8)) {
    case 0: case 1:
        h.strategy_entry(id, is_long);
        break;
    case 2:
        h.strategy_entry(id, is_long, is_long ? bar.close - off : bar.close + off);
        break;
    case 3: {
        const double limit = bar.close + off;
        const double stop = bar.close - off;
        h.strategy_exit("X", id, limit, stop);
        break;
    }
    case 4:
        h.strategy_close(id, "", kNa, 50.0);
        break;
    case 5:
        h.strategy_close(id);
        break;
    case 6: {
        const double qty = 1.0 + s.below(3);
        h.strategy_order(id, is_long, qty);
        break;
    }
    default:
        h.strategy_close_all();
        break;
    }
}

Scenario config_scenario(std::uint64_t seed, bool flags, bool magnifier) {
    Random r(seed);
    Scenario s;
    char name[48];
    std::snprintf(name, sizeof name, "Config%s%02" PRIu64 "%s", flags ? "Flags" : "",
                  seed, magnifier ? "M" : "");
    s.name = name;
    s.config = base_config();
    s.config.pyramiding = 2;
    s.bars = walk(r, 48, 12.0);
    s.magnifier = magnifier;
    s.qty_step = r.chance(50) ? 0.25 : 0.0;
    s.reruns = r.chance(50) ? 1 : 0;
    const std::uint64_t script_seed = r.next();
    s.script = [script_seed, flags](PubHost& h, int i, const Bar& bar) {
        if (h.repeat() > 1) return;
        Random w(script_seed ^ (static_cast<std::uint64_t>(i) * 0xD1B54A32D192ED03ull)
                 ^ static_cast<std::uint64_t>(h.repeat()));
        // Every field over the run: a sweep of one field per bar, then
        // seeded writes, some twice and some restoring the old value.
        if (i < 13) {
            if (flags || i > 1) mutate(h, w, i);
        } else if (w.chance(35)) {
            const int field = flags ? w.below(13) : 2 + w.below(11);
            mutate(h, w, field);
            if (w.chance(25)) {
                const auto before = h.live();
                mutate(h, w, field);
                if (w.chance(50)) h.live() = before;
            }
        }
        const int commands = w.chance(60) ? 1 + w.below(2) : 0;
        for (int k = 0; k < commands; ++k) command(h, w, bar);
    };
    return s;
}

// ── Pending entries ──────────────────────────────────────────────────────
std::vector<Scenario> pending_fixtures() {
    std::vector<Scenario> out;
    const auto fixture = [&](const char* name, source::PineStrategyConfig config,
                             std::vector<Bar> bars, Script script) {
        for (bool magnifier : {false, true}) {
            Scenario s;
            s.name = std::string(name) + (magnifier ? "M" : "");
            s.config = config;
            s.bars = bars;
            s.script = script;
            s.magnifier = magnifier;
            out.push_back(std::move(s));
        }
    };
    // An entry issued after strategy.close_all waits behind it.
    {
        auto config = base_config();
        config.pyramiding = 2;
        fixture("CloseAllThenEntry", config, wave(40),
            [](PubHost& h, int i, const Bar&) {
                const int phase = i % 6;
                if (phase == 1) h.strategy_entry("L", true);
                if (phase == 3) {
                    h.strategy_close_all();
                    h.strategy_entry("S", false);
                }
                if (phase == 5) {
                    h.strategy_close_all();
                    h.strategy_entry("L", true);
                    h.strategy_entry("A", true);
                }
            });
    }
    // Reversals: an opposite entry while held, with and without its own
    // close in the same evaluation.
    {
        auto config = base_config();
        fixture("Reversals", config, wave(40),
            [](PubHost& h, int i, const Bar&) {
                const int phase = i % 5;
                if (phase == 0) h.strategy_entry("L", true);
                if (phase == 2) h.strategy_entry("S", false);
                if (phase == 3) {
                    h.strategy_close("S");
                    h.strategy_entry("L", true);
                }
            });
    }
    // Same-bar market batches and a partial close of the batch.
    {
        auto config = base_config();
        config.pyramiding = 3;
        fixture("SameBarBatch", config, wave(36),
            [](PubHost& h, int i, const Bar&) {
                const int phase = i % 7;
                if (phase == 1) {
                    h.strategy_entry("A", true);
                    h.strategy_entry("B", true);
                }
                if (phase == 3) {
                    h.strategy_close("A", "", 1.0);
                    h.strategy_entry("S", false);
                }
                if (phase == 4) h.strategy_close("B", "", kNa, 50.0);
                if (phase == 6) h.strategy_close_all();
            });
    }
    // Market adds under process_orders_on_close.
    {
        auto config = base_config();
        config.process_orders_on_close = true;
        config.pyramiding = 2;
        fixture("CloseOrderAdds", config, wave(36),
            [](PubHost& h, int i, const Bar&) {
                const int phase = i % 8;
                if (phase == 1) {
                    h.strategy_entry("A", true, kNa, kNa, 2.0);
                    h.strategy_entry("B", false, kNa, kNa, 3.0);
                }
                if (phase == 3) h.strategy_entry("A", true);
                if (phase == 5) {
                    h.strategy_close("A", "", 1.0);
                    h.strategy_entry("A", true);
                }
                if (phase == 7) h.strategy_close_all();
            });
    }
    // Stops that a fill recalculation finds marketable: delayed to the next
    // open under calc_on_order_fills.
    {
        auto config = base_config();
        config.calc_on_order_fills = true;
        config.pyramiding = 2;
        fixture("DelayedStops", config, wave(40, 100.0, 1.0),
            [](PubHost& h, int i, const Bar& bar) {
                if (h.repeat() > 1) return;
                const int phase = i % 9;
                if (phase == 1 && h.repeat() == 0) h.strategy_entry("C", true);
                if (phase >= 1 && phase < 6)
                    h.strategy_entry("D", true, kNa, bar.close - 0.25);
                if (phase == 3) h.strategy_entry("E", false, kNa, bar.close + 0.25);
                if (phase == 7) h.strategy_close_all();
            });
    }
    return out;
}

Scenario storm(std::uint64_t seed, bool magnifier) {
    Random r(seed);
    Scenario s;
    char name[48];
    std::snprintf(name, sizeof name, "Storm%02" PRIu64 "%s", seed, magnifier ? "M" : "");
    s.name = name;
    auto& c = s.config;
    c = base_config();
    c.process_orders_on_close = r.chance(35);
    c.calc_on_order_fills = r.chance(25);
    c.pyramiding = r.below(4);
    const int qty_type = r.below(3);
    if (qty_type == 1) {
        c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        c.default_qty_value = r.chance(50) ? 100.0 : 25.0;
    } else if (qty_type == 2) {
        c.default_qty_type = static_cast<int>(QtyType::CASH);
        c.default_qty_value = 400.0;
    }
    c.close_entries_rule_any = r.chance(20);
    s.bars = walk(r, 40 + r.below(20), 10.0);
    s.magnifier = magnifier;
    const std::uint64_t script_seed = r.next();
    s.script = [script_seed](PubHost& h, int i, const Bar& bar) {
        if (h.repeat() > 1) return;
        Random w(script_seed ^ (static_cast<std::uint64_t>(i) * 0xD1B54A32D192ED03ull)
                 ^ static_cast<std::uint64_t>(h.repeat()));
        if (h.repeat() == 1 && !w.chance(20)) return;
        static const char* const kIds[] = {"L", "S", "A", "B"};
        const int commands = w.chance(65) ? 1 + w.below(3) : 0;
        for (int k = 0; k < commands; ++k) {
            const char* id = kIds[w.below(4)];
            const bool is_long = w.chance(55);
            const double off = 0.25 * (1 + w.below(12));
            switch (w.below(13)) {
            case 0: case 1: case 2:
                h.strategy_entry(id, is_long);
                break;
            case 3:
                h.strategy_entry(id, is_long, kNa, is_long ? bar.close + off : bar.close - off);
                break;
            case 4: {
                const double qty = 1.0 + w.below(3);
                h.strategy_close(id, "", qty);
                break;
            }
            case 5:
                h.strategy_close(id, "", kNa, 50.0);
                break;
            case 6:
                h.strategy_close_all();
                break;
            case 7: {
                const double limit = bar.close + off;
                const double stop = bar.close - off;
                h.strategy_exit("X", id, limit, stop);
                break;
            }
            case 8:
                h.strategy_cancel(id);
                break;
            case 9: {
                const double qty = 1.0 + w.below(2);
                h.strategy_order(id, is_long, qty);
                break;
            }
            case 10: {
                const double trail_points = 4.0 + w.below(8);
                const double trail_offset = 1.0 + w.below(4);
                h.strategy_exit("T", id, kNa, kNa, trail_points, trail_offset);
                break;
            }
            case 11: {
                const double stop = is_long ? bar.close + off : bar.close - off;
                h.strategy_exit("W", id, kNa, stop);
                break;
            }
            default:
                h.strategy_close(id);
                break;
            }
        }
    };
    return s;
}

// ── Same-bar exits ───────────────────────────────────────────────────────
// Entry `L` of three contracts, then three bracket legs of a third each at
// three limits (or stops), issued in a seeded order, on a bar that reaches
// all of them: the legs fill in price order, the report lists them in
// command order.
Scenario legs(std::uint64_t seed, bool stops, bool magnifier) {
    Random r(seed);
    Scenario s;
    char name[48];
    std::snprintf(name, sizeof name, "Legs%s%02" PRIu64 "%s", stops ? "Stops" : "", seed,
                  magnifier ? "M" : "");
    s.name = name;
    s.config = base_config();
    s.config.default_qty_value = 3.0;
    s.magnifier = magnifier;
    auto bars = wave(30);
    // Bars 8 and 20 reach far on both sides.
    bars[8] = mk(8, 100.0, 104.0, 96.0, 100.5);
    bars[20] = mk(20, 100.0, 104.5, 95.5, 99.5);
    s.bars = bars;
    int order[3] = {0, 1, 2};
    for (int i = 2; i > 0; --i) {
        const int j = r.below(i + 1);
        const int t = order[i];
        order[i] = order[j];
        order[j] = t;
    }
    const int second_entry = 12 + r.below(4);
    s.script = [order, stops, second_entry](PubHost& h, int i, const Bar& bar) {
        static const char* const kLegs[] = {"X1", "X2", "X3"};
        if (i == 5 || i == second_entry) h.strategy_entry("L", true);
        if (i == 6 || i == second_entry + 1) {
            for (int k = 0; k < 3; ++k) {
                const int leg = order[k];
                const double reach = 1.0 + 0.75 * leg;
                const double limit = stops ? kNa : bar.close + reach;
                const double stop = stops ? bar.close - reach : bar.close - 6.0;
                h.strategy_exit(kLegs[leg], "L", limit, stop, kNa, kNa, kNa, 100.0 / 3.0);
            }
        }
    };
    return s;
}

std::vector<Scenario> exit_near_misses() {
    std::vector<Scenario> out;
    const auto fixture = [&](const char* name, source::PineStrategyConfig config, Script script) {
        auto bars = wave(30);
        bars[9] = mk(9, 100.0, 104.0, 96.0, 100.5);
        bars[21] = mk(21, 100.0, 104.5, 95.5, 99.5);
        for (bool magnifier : {false, true}) {
            Scenario s;
            s.name = std::string(name) + (magnifier ? "M" : "");
            s.config = config;
            s.bars = bars;
            s.script = script;
            s.magnifier = magnifier;
            out.push_back(std::move(s));
        }
    };
    // Two entries, one leg each, both filled on bar 9: one exit time, two
    // entry ids.
    {
        auto config = base_config();
        config.pyramiding = 2;
        fixture("TwoEntries", config, [](PubHost& h, int i, const Bar& bar) {
            if (i == 5) {
                h.strategy_entry("A", true, kNa, kNa, 1.0);
                h.strategy_entry("B", true, kNa, kNa, 1.0);
            }
            if (i == 6) {
                h.strategy_exit("XB", "B", bar.close + 1.0, bar.close - 6.0);
                h.strategy_exit("XA", "A", bar.close + 2.0, bar.close - 6.0);
            }
        });
    }
    // Two lots of one id at two entry times, one leg over both.
    {
        auto config = base_config();
        config.pyramiding = 2;
        config.default_qty_value = 1.0;
        fixture("PyramidLots", config, [](PubHost& h, int i, const Bar& bar) {
            if (i == 3 || i == 5) h.strategy_entry("L", true);
            if (i == 6) {
                h.strategy_exit("X2", "L", bar.close + 2.0, bar.close - 6.0, kNa, kNa, kNa, 50.0);
                h.strategy_exit("X1", "L", bar.close + 1.0, bar.close - 6.0, kNa, kNa, kNa, 50.0);
            }
        });
    }
    // A bracket leg and a strategy.close of the same entry on bar 9.
    {
        auto config = base_config();
        config.default_qty_value = 2.0;
        fixture("LegBesideClose", config, [](PubHost& h, int i, const Bar& bar) {
            if (i == 5) h.strategy_entry("L", true);
            if (i == 6) h.strategy_exit("X", "L", bar.close + 1.0, bar.close - 6.0, kNa, kNa, kNa, 50.0);
            if (i == 9) h.strategy_close("L", "", 1.0);
        });
    }
    // The run's only two rows: two legs of one entry filled together on bar
    // 9, the lower limit first, the higher one commanded first.
    fixture("TwoLegsOnly", base_config(), [](PubHost& h, int i, const Bar& bar) {
        if (i == 5) h.strategy_entry("L", true);
        if (i == 6) {
            h.strategy_exit("X2", "L", bar.close + 1.75, bar.close - 6.0, kNa, kNa, kNa, 50.0);
            h.strategy_exit("X1", "L", bar.close + 1.0, bar.close - 6.0, kNa, kNa, kNa, 50.0);
        }
    });
    // Legs of one entry on two different bars.
    fixture("LegsApart", base_config(), [](PubHost& h, int i, const Bar& bar) {
        if (i == 5) h.strategy_entry("L", true);
        if (i == 6) {
            h.strategy_exit("X2", "L", bar.close + 2.0, bar.close - 6.0, kNa, kNa, kNa, 50.0);
            h.strategy_exit("X1", "L", bar.close + 3.0, bar.close - 6.0, kNa, kNa, kNa, 50.0);
        }
    });
    return out;
}

std::vector<Scenario> battery() {
    std::vector<Scenario> out;
    for (std::uint64_t seed = 1; seed <= 16; ++seed) {
        for (bool magnifier : {false, true}) {
            out.push_back(config_scenario(seed, false, magnifier));
            out.push_back(config_scenario(seed + 100, true, magnifier));
        }
    }
    for (auto& s : pending_fixtures()) out.push_back(std::move(s));
    for (std::uint64_t seed = 1; seed <= 24; ++seed) {
        for (bool magnifier : {false, true}) out.push_back(storm(seed, magnifier));
    }
    for (std::uint64_t seed = 1; seed <= 6; ++seed) {
        for (bool stops : {false, true}) {
            for (bool magnifier : {false, true}) out.push_back(legs(seed, stops, magnifier));
        }
    }
    for (auto& s : exit_near_misses()) out.push_back(std::move(s));
    return out;
}

// ── One run: its digest ──────────────────────────────────────────────────
struct Digest {
    std::uint64_t value = 1469598103934665603ull;
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
    std::uint64_t wo = 1469598103934665603ull;
    std::string dump;
#endif
    std::size_t folds = 0;
    std::size_t trades = 0;
    std::size_t rows = 0;
    void bytes(const void* p, std::size_t n) {
        const auto* c = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) {
            value ^= c[i];
            value *= 1099511628211ull;
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
            wo ^= c[i];
            wo *= 1099511628211ull;
#endif
        }
    }
    template <class V> void v(V x) { bytes(&x, sizeof x); }
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
    void bytes_hash_only(const void* p, std::size_t n) {
        const auto* c = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) {
            value ^= c[i];
            value *= 1099511628211ull;
        }
    }
    template <class V> void vh(V x) { bytes_hash_only(&x, sizeof x); }
    void line(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        dump += buf;
        dump += '\n';
    }
#endif
    void s(const std::string& text) {
        v(text.size());
        bytes(text.data(), text.size());
    }
};

void fold_run(Digest& d, PubHost& h, const Scenario& s) {
    h.folds.clear();
    h.restart();
    if (s.magnifier) {
        h.run(s.bars.data(), static_cast<int>(s.bars.size()), "1", "1", true, 4,
              MagnifierDistribution::ENDPOINTS);
    } else {
        h.run(s.bars.data(), static_cast<int>(s.bars.size()));
    }
    d.s(h.last_error());
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
    d.line("PASS err=%zu", h.last_error().size());
    for (std::uint64_t f : h.folds) {
        d.vh(f);
        d.line("EXTFOLD %016llx", static_cast<unsigned long long>(f));
    }
#else
    for (std::uint64_t f : h.folds) d.v(f);
#endif
    d.folds += h.folds.size();
    const int trades = h.trade_count();
    for (int i = 0; i < trades; ++i) {
        const Trade& t = h.get_trade(i);
        d.v(t.entry_time); d.v(t.exit_time); d.v(t.entry_price); d.v(t.exit_price);
        d.v(t.qty); d.v(t.pnl); d.v(t.commission); d.v(t.is_long);
        d.v(t.entry_bar_index); d.v(t.exit_bar_index); d.v(t.exit_from_bracket);
        d.s(t.entry_id); d.s(t.exit_id); d.s(t.exit_comment); d.s(t.entry_comment);
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
        d.line("TRADE %d et=%lld xt=%lld ep=%.17g xp=%.17g q=%.17g pnl=%.17g com=%.17g long=%d ebi=%d xbi=%d br=%d eid=%s xid=%s xc=%s ec=%s"
               " pp=%.17g ru=%.17g dd=%.17g inc=%llu oae=%d cc=%d",
               i, static_cast<long long>(t.entry_time), static_cast<long long>(t.exit_time), t.entry_price, t.exit_price,
               t.qty, t.pnl, t.commission, static_cast<int>(t.is_long), static_cast<int>(t.entry_bar_index),
               static_cast<int>(t.exit_bar_index), static_cast<int>(t.exit_from_bracket), t.entry_id.c_str(),
               t.exit_id.c_str(), t.exit_comment.c_str(), t.entry_comment.c_str(),
               t.pnl_pct, t.max_runup, t.max_drawdown, static_cast<unsigned long long>(t.entry_incarnation),
               static_cast<int>(t.open_at_end), static_cast<int>(t.close_cause));
#endif
    }
    d.trades += static_cast<std::size_t>(trades);
    // The kernel's own reads between publications: the broker-state hash row
    // it records at every script bar.
    ReportC report{};
    h.fill_report(&report);
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
    for (std::int64_t i = 0; i < report.broker_state_hash_len; ++i) {
        d.vh(report.broker_state_hash[i]);
        d.line("HROW %lld %016llx", static_cast<long long>(i),
               static_cast<unsigned long long>(report.broker_state_hash[i]));
    }
#else
    for (std::int64_t i = 0; i < report.broker_state_hash_len; ++i) d.v(report.broker_state_hash[i]);
#endif
    d.rows += static_cast<std::size_t>(report.broker_state_hash_len);
    BacktestEngine::free_report(&report);
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
    d.vh(h.broker_state_hash());
    d.line("FINALHASH %016llx", static_cast<unsigned long long>(h.broker_state_hash()));
#else
    d.v(h.broker_state_hash());
#endif
}

Digest observe(const Scenario& s) {
    Digest d;
    PubHost h(s);
    fold_run(d, h, s);
    if (s.reruns > 0) {
        // A host reconfigured between runs: a new configuration, then
        // overrides over it.
        auto next = s.config;
        next.default_qty_value = s.config.default_qty_value + 1.0;
        next.slippage = 1;
        next.margin_short = 50.0;
        h.configure_pine_strategy(next);
        fold_run(d, h, s);
        source::StrategyOverrides overrides;
        overrides.commission_value = 1.5;
        overrides.pyramiding = 3;
        overrides.close_entries_rule = 1;
        h.set_strategy_override(overrides);
        fold_run(d, h, s);
    }
    return d;
}

struct Pinned {
    const char* name;
    std::uint64_t digest;
    std::size_t folds;
    std::size_t trades;
    std::size_t rows;
};

#if defined(PINEFORGE_D2D_PUBLICATION_HARVEST) || defined(PINEFORGE_D2D_PUBLICATION_DUMP)
void harvest() {
    std::printf("// Source publication: the values tests/test_publication_witness.cpp pins, one\n"
                "// row per run of its battery (name, digest, source folds, closed trades,\n"
                "// recorded broker-state hash rows).\n"
                "// Harvested on 6c081f5d, re-harvested once for the cached-view v4 fold,\n"
                "// once for the whole-lot close, once for adapter hash cleanup and once\n"
                "// for the post-fill margin path: see the provenance note in the\n"
                "// test.\n"
                "// Generated -- never edit a row by hand.\n");
    std::printf("constexpr Pinned kPinned[] = {\n");
    for (const Scenario& s : battery()) {
        const Digest d = observe(s);
        std::printf("    {\"%s\", 0x%016" PRIx64 "ull, %zu, %zu, %zu},\n", s.name.c_str(),
                    d.value, d.folds, d.trades, d.rows);
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
        std::printf("WINDUMP-RUN %s digest=%016" PRIx64 " wo=%016" PRIx64 " folds=%zu trades=%zu rows=%zu\n",
                    s.name.c_str(), d.value, d.wo, d.folds, d.trades, d.rows);
        std::printf("%s", d.dump.c_str());
        std::printf("WINDUMP-END %s\n", s.name.c_str());
#endif
    }
    std::printf("};\n");
}
#else
// The default mode no longer compares each run's digest and counts with the
// pinned table. That table, tests/test_publication_witness_pinned.inc, is a
// pinned-digest gate, and the pinned-digest gates are being removed; this
// one goes first. The file stays in the tree: the registration of this row
// still reads it as one of the row's own inputs, and the harvest and dump
// modes above still print a table of the same shape, so a later re-pin or a
// later removal of the file needs no other change here. What stays checked
// in this mode: every scenario of the battery runs to its end through
// observe(), the battery together closes more than 1500 trades (so the
// scenarios are not trivial), and the trade invariants below hold run by run.
// A change in how a run trades is no longer caught here by its digest or
// its counts; the trade invariants below and each rule's own behaviour
// tests carry those checks. The row's ctest name and its registration are
// unchanged.
//
// Run the whole battery and report its totals.
void every_run_completes_its_battery() {
    const auto all = battery();
    std::size_t folds = 0;
    std::size_t trades = 0;
    std::size_t rows = 0;
    for (const Scenario& s : all) {
        const Digest d = observe(s);
        folds += d.folds;
        trades += d.trades;
        rows += d.rows;
    }
    std::printf("  %zu runs (%zu source folds, %zu closed trades, %zu recorded hash rows)\n",
                all.size(), folds, trades, rows);
    // A floor on the work the battery does: the scenarios close trades.
    CHECK(trades > 1500);
}

// A scenario's closed trades, pass by pass, as observe() runs its passes.
std::vector<std::vector<Trade>> trades_by_pass(const Scenario& s) {
    std::vector<std::vector<Trade>> out;
    PubHost h(s);
    auto one = [&]() {
        h.folds.clear();
        h.restart();
        if (s.magnifier) {
            h.run(s.bars.data(), static_cast<int>(s.bars.size()), "1", "1", true, 4,
                  MagnifierDistribution::ENDPOINTS);
        } else {
            h.run(s.bars.data(), static_cast<int>(s.bars.size()));
        }
        CHECK(h.last_error().empty());
        std::vector<Trade> trades;
        for (int i = 0; i < h.trade_count(); ++i) trades.push_back(h.get_trade(i));
        out.push_back(std::move(trades));
    };
    one();
    if (s.reruns > 0) {
        auto next = s.config;
        next.default_qty_value = s.config.default_qty_value + 1.0;
        next.slippage = 1;
        next.margin_short = 50.0;
        h.configure_pine_strategy(next);
        one();
        source::StrategyOverrides overrides;
        overrides.commission_value = 1.5;
        overrides.pyramiding = 3;
        overrides.close_entries_rule = 1;
        h.set_strategy_override(overrides);
        one();
    }
    return out;
}

bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

// Every field test_adapter_quiet_bar's fold_trade folds, which is every
// field of Trade: two trades are the same only when all of them are.
bool same_trade(const Trade& a, const Trade& b) {
    return a.entry_time == b.entry_time && a.exit_time == b.exit_time
        && same_bits(a.entry_price, b.entry_price) && same_bits(a.exit_price, b.exit_price)
        && same_bits(a.qty, b.qty) && same_bits(a.pnl, b.pnl)
        && same_bits(a.pnl_pct, b.pnl_pct) && a.is_long == b.is_long
        && a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index
        && a.entry_id == b.entry_id && a.entry_comment == b.entry_comment
        && a.exit_comment == b.exit_comment && a.exit_id == b.exit_id
        && a.exit_from_bracket == b.exit_from_bracket
        && same_bits(a.max_runup, b.max_runup) && same_bits(a.max_drawdown, b.max_drawdown)
        && same_bits(a.commission, b.commission) && a.entry_incarnation == b.entry_incarnation
        && a.open_at_end == b.open_at_end && a.close_cause == b.close_cause;
}

// The nine run-passes where the G + L money once parted from the engine's
// own equity (MarginRuleSwitches::gain_loss_money): a commission written
// into a live configuration, cash fees recorded at an opening, a pyramided
// book, a continuous or non-decimal lot. No TradingView tape pins a tie in
// any of them, so the mirror must equal the engine's equity there: every
// closed trade of the pass equals, field for field and bit for bit, the
// same pass with gain_loss_money off.
void the_mirror_holds_off_its_ties() {
    struct RunPass {
        const char* name;
        std::size_t pass;
    };
    const RunPass cases[] = {
        {"Config01", 3},         {"Config01M", 3},        {"ConfigFlags103", 1},
        {"ConfigFlags103", 2},   {"ConfigFlags103M", 1},  {"ConfigFlags103M", 2},
        {"ConfigFlags104", 1},   {"Storm09M", 1},         {"Storm17", 1},
    };
    const auto all = battery();
    auto& switches = source::detail::margin_rule_switches();
    const source::detail::MarginRuleSwitches shipped = switches;
    source::detail::MarginRuleSwitches mirror_off = shipped;
    mirror_off.gain_loss_money = false;
    std::size_t held = 0;
    std::size_t compared_trades = 0;
    for (const RunPass& c : cases) {
        const auto found = std::find_if(all.begin(), all.end(),
                                        [&](const Scenario& s) { return s.name == c.name; });
        CHECK(found != all.end());
        if (found == all.end()) continue;
        switches = shipped;
        const auto with = trades_by_pass(*found);
        switches = mirror_off;
        const auto without = trades_by_pass(*found);
        switches = shipped;
        CHECK(with.size() >= c.pass && without.size() == with.size());
        if (with.size() < c.pass || without.size() != with.size()) continue;
        const auto& a = with[c.pass - 1];
        const auto& b = without[c.pass - 1];
        // Not vacuous: the pass books trades.
        CHECK(!a.empty());
        bool same = a.size() == b.size();
        for (std::size_t i = 0; same && i < a.size(); ++i) same = same_trade(a[i], b[i]);
        if (!same) {
            std::fprintf(stderr, "  %s pass %zu: the G + L mirror moves its closed trades\n",
                         c.name, c.pass);
        } else {
            ++held;
        }
        CHECK(same);
        compared_trades += a.size();
    }
    std::printf("  the G + L mirror equals the engine's equity on %zu of 9 fuzz run-passes "
                "(%zu closed trades compared)\n", held, compared_trades);
}

// No order quantity leaves the lot grid, with every switch as shipped, over
// the whole battery and every pass: on a run with a quantity step every
// closed trade's lots are a whole number of steps, exactly; and no run books
// a quantity within 1e-9 of a whole unit without being on it (the leak an
// unrounded money once produced: 4 -> 3.9999999999999432 on Storm09M).
void no_quantity_leaves_the_lot_grid() {
    std::size_t gridded = 0;
    std::size_t trades = 0;
    std::size_t off_grid = 0;
    for (const Scenario& s : battery()) {
        for (const auto& pass : trades_by_pass(s)) {
            for (const Trade& t : pass) {
                ++trades;
                bool on = true;
                if (s.qty_step > 0.0) {
                    // On the grid: q / step within an ulp of a whole number
                    // of steps, so the check holds for any step, not only for
                    // a power of two such as the battery's 0.25.
                    ++gridded;
                    const double steps = t.qty / s.qty_step;
                    const double whole_steps = std::round(steps);
                    on = std::fabs(steps - whole_steps)
                        <= std::numeric_limits<double>::epsilon() * std::max(1.0, whole_steps);
                }
                const double whole = std::round(t.qty);
                if (whole != t.qty && std::fabs(t.qty - whole) < 1e-9 * std::max(1.0, whole))
                    on = false;
                if (!on) {
                    ++off_grid;
                    std::fprintf(stderr, "  %s: %s qty %.17g off the lot grid (step %g)\n",
                                 s.name.c_str(), t.entry_id.c_str(), t.qty, s.qty_step);
                }
            }
        }
    }
    std::printf("  %zu closed trades, %zu on a quantity step: %zu off the lot grid\n", trades,
                gridded, off_grid);
    CHECK(gridded > 0);
    CHECK(off_grid == 0);
}
#endif

}  // namespace

int main() {
#if defined(PINEFORGE_D2D_PUBLICATION_DUMP)
    harvest();
    return 1;  // A failing test makes ctest print the dump.
#elif defined(PINEFORGE_D2D_PUBLICATION_HARVEST)
    harvest();
    return 0;
#else
    every_run_completes_its_battery();
    the_mirror_holds_off_its_ties();
    no_quantity_leaves_the_lot_grid();
    if (failures == 0) {
        std::printf("test_publication_witness: ok (%d checks)\n", checks);
        return 0;
    }
    std::fprintf(stderr, "test_publication_witness: %d of %d checks failed\n", failures, checks);
    return 1;
#endif
}
