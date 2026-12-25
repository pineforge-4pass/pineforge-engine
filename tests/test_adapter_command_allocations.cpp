// Command allocation reduction: the Pine adapter's command path copies and allocates less,
// and every value it feeds is the one it fed.
//
// A re-issued source command used to copy the predecessor's whole placement
// row (1.9 KB) to read a dozen of its fields, allocate the L4c priority's
// candidate list at every accepted command and every bar open whatever the
// run's configuration, and give back the replaced request's source-key node
// only to allocate a new one for its successor. The row is now read in place
// (its legs, the one field reset before the last read, move out at the
// reset), no candidate list is built, and the key's node is carried over to
// the successor. The witness is data:
//
//   * three scripts that re-issue commands at every bar -- an exit bracket
//     re-priced every bar (the runtime replay's script), a limit entry
//     re-priced while flat with its bracket, and a trailing exit whose offset
//     alone changes (kept in place) or whose activation changes (replaced) --
//     each with process_orders_on_close off and on, and with the bar
//     magnifier off and on;
//   * every recorded broker-state hash row, the final broker-state hash and
//     every trade, folded into digests;
//
// observed on engine main f71cd820 (the tree before this lane) and pinned
// here. For portability, the
// projection folds one fixed execution hash instead of the consumer's
// continuation, and every price sits on its tick.
//
// And the allocation count of a re-issued strategy.exit, taken inside the
// call after a warm-up: at most kAllocationsPerReissue. This half FAILS on
// f71cd820, where the call allocated the priority candidates for each of its
// two legs and a key node for each successor on top of what it still needs
// (a definition per replaced leg, the bracket roster's member and the leg
// lifecycle's prices, the reservation scan).
//
// Provenance of the pinned data: this TU, compiled unchanged against the
// f71cd820 library with -DPINEFORGE_L5_HARVEST, which prints the observed
// values as the initializers below instead of checking them (the allocation
// half is skipped there). Rebuild them the same way; never edit one by hand.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

// Counts the re-issued exit's heap allocations: every replaceable form, one
// allocator.
#include "global_allocation_replacement.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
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

constexpr std::uint64_t kProbeExecutionHash = 0x5eed1234abcd00f5ull;
constexpr std::int64_t T = 1736121600000LL;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr int kBars = 60;
// A re-issued exit allocates at most this many times inside the call.
constexpr std::size_t kAllocationsPerReissue = 8;

enum class Script { ExitReissue, FarReissue, EntryReissue, TrailReissue };

const char* name_of(Script script) {
    switch (script) {
    case Script::ExitReissue: return "ExitReissue";
    case Script::FarReissue: return "FarReissue";
    case Script::EntryReissue: return "EntryReissue";
    case Script::TrailReissue: return "TrailReissue";
    }
    return "?";
}

// A slow wave in quarter ticks: prices rise and fall through the levels the
// scripts place, so brackets fill and re-open.
std::vector<Bar> tape() {
    std::vector<Bar> bars;
    for (int i = 0; i < kBars; ++i) {
        const int phase = i % 12;
        const int triangle = phase < 6 ? phase : 12 - phase;
        const double p = 100.0 + 0.75 * triangle + 0.25 * (i % 3);
        bars.push_back({p, p + 0.5, p - 0.5, p + 0.25, 1.0,
                        T + static_cast<std::int64_t>(i) * 60000});
    }
    return bars;
}

class ReissueHost final : public source::PineStrategyHost {
public:
    ReissueHost(Script script, bool pooc) : script_(script) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        source::PineStrategyConfig config;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.0;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        config.process_orders_on_close = pooc;
        configure_pine_strategy(config);
        set_broker_state_hash_recording(true);
    }

    std::uint64_t broker_state_hash_projection() const override {
        return broker_state_hash_from_execution_hash(kProbeExecutionHash);
    }

    // Allocations inside the re-issued exit calls of bars [10, kBars - 5).
    std::size_t counted = 0;
    int counted_calls = 0;

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        switch (script_) {
        case Script::ExitReissue: exit_reissue(i, bar, 2.0); break;
        case Script::FarReissue: exit_reissue(i, bar, 50.0); break;
        case Script::EntryReissue: entry_reissue(i, bar); break;
        case Script::TrailReissue: trail_reissue(i, bar); break;
        }
    }

private:
    // The runtime replay's script: one entry, then its bracket re-priced at
    // every bar, `away` from the close; every 15th bar the book is closed
    // and re-entered.
    void exit_reissue(int i, const Bar& bar, double away) {
        if (i % 15 == 0) strategy_entry("L", true);
        if (i % 15 == 14) strategy_close_all();
        if (live_position_size() > 0.0) {
            const bool counting = i >= 10 && i < kBars - 5;
            const std::size_t before = global_allocation::allocations;
            strategy_exit("guard", "L", bar.close + away, bar.close - away);
            if (counting) {
                counted += global_allocation::allocations - before;
                ++counted_calls;
            }
        }
    }

    // A limit entry re-priced while flat, bracketed at once; the book is
    // closed every 9th bar.
    void entry_reissue(int i, const Bar& bar) {
        if (live_position_size() == 0.0) {
            strategy_entry("E", true, bar.close - 0.25);
            strategy_exit("x", "E", bar.close + 0.75, bar.close - 1.25);
        }
        if (i % 9 == 8) strategy_close_all();
    }

    // A trailing exit: its offset alone changes on most bars (the leg is
    // kept in place), its activation every 4th bar (the leg is replaced).
    void trail_reissue(int i, const Bar&) {
        if (i % 20 == 0) strategy_entry("T", true);
        if (live_position_size() > 0.0) {
            const double points = (i / 4) % 2 == 0 ? 4.0 : 6.0;
            const double offset = 2.0 + (i % 3);
            strategy_exit("t", "T", kNa, kNa, points, offset, kNa, 100.0, "");
        }
        if (i % 20 == 19) strategy_close_all();
    }

    Script script_;
};

std::uint64_t fold(std::uint64_t h, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        h ^= (value >> (8 * i)) & 0xffu;
        h *= 1099511628211ull;
    }
    return h;
}
std::uint64_t fold_double(std::uint64_t h, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    return fold(h, bits);
}

struct Observed {
    std::uint64_t rows_digest = 0;
    std::uint64_t rows = 0;
    std::uint64_t final_hash = 0;
    std::uint64_t trades_digest = 0;
    int trades = 0;
};

Observed run(ReissueHost& host, bool magnifier) {
    const auto bars = tape();
    if (magnifier) {
        host.run(bars.data(), static_cast<int>(bars.size()), "", "", true, 4,
                 MagnifierDistribution::ENDPOINTS);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()));
    }
    CHECK(host.last_error().empty());
    Observed out;
    ReportC report{};
    host.fill_report(&report);
    std::uint64_t rows = 1469598103934665603ull;
    for (std::int64_t i = 0; i < report.broker_state_hash_len; ++i)
        rows = fold(rows, report.broker_state_hash[i]);
    out.rows = static_cast<std::uint64_t>(report.broker_state_hash_len);
    out.rows_digest = rows;
    std::uint64_t trades = 1469598103934665603ull;
    for (int i = 0; i < report.trades_len; ++i) {
        const TradeC& t = report.trades[i];
        trades = fold(trades, static_cast<std::uint64_t>(t.entry_time));
        trades = fold(trades, static_cast<std::uint64_t>(t.exit_time));
        trades = fold_double(trades, t.entry_price);
        trades = fold_double(trades, t.exit_price);
        trades = fold_double(trades, t.qty);
        trades = fold(trades, static_cast<std::uint64_t>(t.open_at_end));
    }
    out.trades = report.trades_len;
    out.trades_digest = trades;
    BacktestEngine::free_report(&report);
    out.final_hash = host.broker_state_hash();
    return out;
}

Observed observe(Script script, bool pooc, bool magnifier) {
    ReissueHost host(script, pooc);
    return run(host, magnifier);
}

struct Pin {
    Script script;
    bool pooc;
    bool magnifier;
    std::uint64_t rows_digest;
    std::uint64_t rows;
    std::uint64_t final_hash;
    std::uint64_t trades_digest;
    int trades;
};

constexpr Script kScripts[] = {Script::ExitReissue, Script::FarReissue, Script::EntryReissue,
                               Script::TrailReissue};

#ifndef PINEFORGE_L5_HARVEST
// expectation corrected (32 values), because v19's broker-state hash folds the closed rows as their count and a running digest, each row once when it is final (pineforge-broker-state/v19); this host projects one fixed execution hash, so the continuation does not enter; the recorded row count, the trades and the trade digest did not move; re-harvested the same way on the closed-row hashing integration tree; the closed-row hashing commit (6211dc94) gives the same rows:
//   Script::ExitReissue/false/false: rows_digest 0x45d5a3f28f256742ull -> 0xc5e49674997eb2ffull, final_hash 3451175041936365899ull -> 2994629124978087589ull
//   Script::ExitReissue/false/true: rows_digest 0x80eab7cde808d29dull -> 0x50af34b38baba1a4ull, final_hash 3349836046584918293ull -> 240956321056682147ull
//   Script::ExitReissue/true/false: rows_digest 0xa407c51973a95e40ull -> 0xfdd67afcaf5a1874ull, final_hash 15593133390039186596ull -> 4256117574465486300ull
//   Script::ExitReissue/true/true: rows_digest 0x5dc24488611c94f6ull -> 0x463341731946cf56ull, final_hash 13389315872770548534ull -> 1698320762378244830ull
//   Script::FarReissue/false/false: rows_digest 0x90c55410be880c61ull -> 0x20b8d643a3410913ull, final_hash 4795263033029944303ull -> 16681204851028006305ull
//   Script::FarReissue/false/true: rows_digest 0x53de86c211400e2bull -> 0x768203bfe6d5db96ull, final_hash 7085062931073367593ull -> 18345791997150650615ull
//   Script::FarReissue/true/false: rows_digest 0x41a848f356565f04ull -> 0xb81f553a69cfde7aull, final_hash 4162186342665973035ull -> 13089464396311421050ull
//   Script::FarReissue/true/true: rows_digest 0xd19316cdd18ba053ull -> 0x92fd0e65d9dada81ull, final_hash 10470574206823754130ull -> 11491809416163993779ull
//   Script::EntryReissue/false/false: rows_digest 0x753c27da77a1c5c2ull -> 0x7eeb1bf4f670ff49ull, final_hash 14321596246514279969ull -> 2762439606879927543ull
//   Script::EntryReissue/false/true: rows_digest 0x695b8c3c1a8244cdull -> 0x5e6b74b25add1d67ull, final_hash 10240597316547809238ull -> 11432021388847824369ull
//   Script::EntryReissue/true/false: rows_digest 0xf584c31ffd881384ull -> 0xfb14c04ecd2e82f5ull, final_hash 934878913592489708ull -> 15037004286527014866ull
//   Script::EntryReissue/true/true: rows_digest 0x3ea867ac99f2c805ull -> 0x45797c58e517d01eull, final_hash 17516905965457890816ull -> 9006290945422360539ull
//   Script::TrailReissue/false/false: rows_digest 0xbd823480afcc5235ull -> 0x10c60c48a36cd05full, final_hash 14116140155614560946ull -> 18306373629755674648ull
//   Script::TrailReissue/false/true: rows_digest 0xb2c05957b38959a0ull -> 0x88cc0cc66ad1062eull, final_hash 18289793877175804168ull -> 12308026923819682198ull
//   Script::TrailReissue/true/false: rows_digest 0xf40cdfc297ff459full -> 0x44d64237cf2066ecull, final_hash 9568522095434219343ull -> 2164334703724393590ull
//   Script::TrailReissue/true/true: rows_digest 0xc87c34af2c4b274bull -> 0x5397e85d70d98a2aull, final_hash 1972430874561998796ull -> 1382406362180372336ull
// expectation corrected (v19-E, 32 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); this host projects one fixed execution hash, so the continuation does not enter; the recorded row count, the trades and the trade digest did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   Script::ExitReissue/false/false: rows_digest 0xc5e49674997eb2ffull -> 0x378e8175f07c1d5dull, final_hash 2994629124978087589ull -> 5455427604675993531ull
//   Script::ExitReissue/false/true: rows_digest 0x50af34b38baba1a4ull -> 0x9d581c7efdf21626ull, final_hash 240956321056682147ull -> 5124001802418948517ull
//   Script::ExitReissue/true/false: rows_digest 0xfdd67afcaf5a1874ull -> 0x123a4d26c1440e48ull, final_hash 4256117574465486300ull -> 10475037478956129116ull
//   Script::ExitReissue/true/true: rows_digest 0x463341731946cf56ull -> 0xb8720a7926815bb3ull, final_hash 1698320762378244830ull -> 12173222249000782328ull
//   Script::FarReissue/false/false: rows_digest 0x20b8d643a3410913ull -> 0xdece58a579c5d8e0ull, final_hash 16681204851028006305ull -> 7214211385822448325ull
//   Script::FarReissue/false/true: rows_digest 0x768203bfe6d5db96ull -> 0x0bb13210fd7346c1ull, final_hash 18345791997150650615ull -> 10717416948830322455ull
//   Script::FarReissue/true/false: rows_digest 0xb81f553a69cfde7aull -> 0xfa15c45dc0196e57ull, final_hash 13089464396311421050ull -> 14180767476349608391ull
//   Script::FarReissue/true/true: rows_digest 0x92fd0e65d9dada81ull -> 0xdd4e85623e945fdaull, final_hash 11491809416163993779ull -> 12801755778883560301ull
//   Script::EntryReissue/false/false: rows_digest 0x7eeb1bf4f670ff49ull -> 0xf3e42100cdc76867ull, final_hash 2762439606879927543ull -> 18427522613823696029ull
//   Script::EntryReissue/false/true: rows_digest 0x5e6b74b25add1d67ull -> 0x1781a3542d87a7c9ull, final_hash 11432021388847824369ull -> 5868802478351644387ull
//   Script::EntryReissue/true/false: rows_digest 0xfb14c04ecd2e82f5ull -> 0x592d4b5617d2b6fcull, final_hash 15037004286527014866ull -> 11220719029914513450ull
//   Script::EntryReissue/true/true: rows_digest 0x45797c58e517d01eull -> 0x4afd65bc6d977d03ull, final_hash 9006290945422360539ull -> 12913321619721074841ull
//   Script::TrailReissue/false/false: rows_digest 0x10c60c48a36cd05full -> 0x08a2398c615ddd5bull, final_hash 18306373629755674648ull -> 8598862747086083069ull
//   Script::TrailReissue/false/true: rows_digest 0x88cc0cc66ad1062eull -> 0x56954a0db7786b71ull, final_hash 12308026923819682198ull -> 5779925080749936105ull
//   Script::TrailReissue/true/false: rows_digest 0x44d64237cf2066ecull -> 0x09315718e551137full, final_hash 2164334703724393590ull -> 269689715775399305ull
//   Script::TrailReissue/true/true: rows_digest 0x5397e85d70d98a2aull -> 0x5ef417ff409d6fadull, final_hash 1382406362180372336ull -> 3401687048604417982ull
// expectation corrected (v19-D, 8 values), because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); this host projects one fixed execution hash, so the continuation does not enter; the recorded row count, the trades and the trade digest did not move; harvested with the TU's own switch on this tree (r5/v19-d):
//   Script::EntryReissue/false/false: rows_digest 0xf3e42100cdc76867ull -> 0x4530d69ae4e1a298ull, final_hash 18427522613823696029ull -> 17005496595750190628ull
//   Script::EntryReissue/false/true: rows_digest 0x1781a3542d87a7c9ull -> 0xf4677e5c1916337full, final_hash 5868802478351644387ull -> 9541687758077282854ull
//   Script::EntryReissue/true/false: rows_digest 0x592d4b5617d2b6fcull -> 0x379d985d7c93b652ull, final_hash 11220719029914513450ull -> 7904694474988279479ull
//   Script::EntryReissue/true/true: rows_digest 0x4afd65bc6d977d03ull -> 0x2fd97b436aac3c5dull, final_hash 12913321619721074841ull -> 8582209322861755784ull
// expectation corrected (adapter hash cleanup, 32 values), because the Pine hashes change within v19: dead PineExecutionAdapter::path_order_ leaves pineforge-source-adapter/v4, script cancellation retires every named exit leg and the kernel releases withdrawn legs, and unbindable origins leave their kernel cohort rosters; this host's fixed execution hash excludes the continuation; recorded row count, trades and trade digest stay unchanged; this TU's harvest switch reproduced every old pin on main 91d65ad6 and harvested the corrected tree:
//   Script::ExitReissue/false/false: rows_digest 0x378e8175f07c1d5dull -> 0xab588834fadd3803ull, final_hash 5455427604675993531ull -> 5699976773346796219ull
//   Script::ExitReissue/false/true: rows_digest 0x9d581c7efdf21626ull -> 0x31d20a68825b4041ull, final_hash 5124001802418948517ull -> 5368550971089751205ull
//   Script::ExitReissue/true/false: rows_digest 0x123a4d26c1440e48ull -> 0xcecfebbbe86fc767ull, final_hash 10475037478956129116ull -> 6863695800300943516ull
//   Script::ExitReissue/true/true: rows_digest 0xb8720a7926815bb3ull -> 0x6209f50bb7d9d6acull, final_hash 12173222249000782328ull -> 1107562895774304952ull
//   Script::FarReissue/false/false: rows_digest 0xdece58a579c5d8e0ull -> 0xdf6b23adbf03e66eull, final_hash 7214211385822448325ull -> 873772099948613669ull
//   Script::FarReissue/false/true: rows_digest 0x0bb13210fd7346c1ull -> 0xa3863ebe522e6dbeull, final_hash 10717416948830322455ull -> 4285418729649473335ull
//   Script::FarReissue/true/false: rows_digest 0xfa15c45dc0196e57ull -> 0x688ef29ae4ccdebeull, final_hash 14180767476349608391ull -> 1841254732555988423ull
//   Script::FarReissue/true/true: rows_digest 0xdd4e85623e945fdaull -> 0xf4c8662f18c74e7bull, final_hash 12801755778883560301ull -> 462243035089940333ull
//   Script::EntryReissue/false/false: rows_digest 0x4530d69ae4e1a298ull -> 0x80ea582d7a285f56ull, final_hash 17005496595750190628ull -> 2970596418120183524ull
//   Script::EntryReissue/false/true: rows_digest 0xf4677e5c1916337full -> 0xa4e881bd0166e308ull, final_hash 9541687758077282854ull -> 10388992876317270182ull
//   Script::EntryReissue/true/false: rows_digest 0x379d985d7c93b652ull -> 0xc01d27d0c8fd1cadull, final_hash 7904694474988279479ull -> 8910455723513195319ull
//   Script::EntryReissue/true/true: rows_digest 0x2fd97b436aac3c5dull -> 0x2bf51a0396f73773ull, final_hash 8582209322861755784ull -> 5882765811046345928ull
//   Script::TrailReissue/false/false: rows_digest 0x08a2398c615ddd5bull -> 0x27b9526d5e960dafull, final_hash 8598862747086083069ull -> 1551066713552723293ull
//   Script::TrailReissue/false/true: rows_digest 0x56954a0db7786b71ull -> 0x12bab345b4c21bdeull, final_hash 5779925080749936105ull -> 5117488907256490505ull
//   Script::TrailReissue/true/false: rows_digest 0x09315718e551137full -> 0xbae98e9f6da67e3dull, final_hash 269689715775399305ull -> 1320551696866588489ull
//   Script::TrailReissue/true/true: rows_digest 0x5ef417ff409d6fadull -> 0x7e3565d7ef6b9c34ull, final_hash 3401687048604417982ull -> 12226981095802833438ull
// expectation corrected (integrated source rules v19 hash correction, 32 values over 16 rows), because hashes change within unreleased v19: the Pine excursion model leaves the source fold, FIFO exits reserve their own entry quantity, transient coof_fill_forced_ and the post-fill margin waypoint enter the fold, and cash-fee percent-of-equity sizing folds the snapshot's strategy.equity; every intervening commit kept the pins from the pending-entry timestamp correction (1518fa8f); this TU's switch harvested the integrated tree and every commit boundary; this host's fixed execution hash excludes the continuation; recorded row count, trades and trade digest stay unchanged:
//   Script::ExitReissue/false/false: rows_digest 0xab588834fadd3803ull -> 0x531f1841e4e5968dull, final_hash 5699976773346796219ull -> 2515667530823692736ull [H-THIN]
//   Script::ExitReissue/false/true: rows_digest 0x31d20a68825b4041ull -> 0x904f0e658a3f9a84ull, final_hash 5368550971089751205ull -> 10620900185585014094ull [H-THIN]
//   Script::ExitReissue/true/false: rows_digest 0xcecfebbbe86fc767ull -> 0xb7d5805919147374ull, final_hash 6863695800300943516ull -> 15062163376854141177ull [H-THIN]
//   Script::ExitReissue/true/true: rows_digest 0x6209f50bb7d9d6acull -> 0x5b2a95f0e24225afull, final_hash 1107562895774304952ull -> 14855689204879364685ull [H-THIN]
//   Script::FarReissue/false/false: rows_digest 0xdf6b23adbf03e66eull -> 0x46b2ec207c22c83eull, final_hash 873772099948613669ull -> 15192390774338051974ull [H-THIN]
//   Script::FarReissue/false/true: rows_digest 0xa3863ebe522e6dbeull -> 0x57bcf2f81127cb7cull, final_hash 4285418729649473335ull -> 2459246240855329928ull [H-THIN]
//   Script::FarReissue/true/false: rows_digest 0x688ef29ae4ccdebeull -> 0x423a3c703f0df268ull, final_hash 1841254732555988423ull -> 15244552330600615048ull [H-THIN]
//   Script::FarReissue/true/true: rows_digest 0xf4c8662f18c74e7bull -> 0xa76d150ee8cd57c8ull, final_hash 462243035089940333ull -> 14117483659754983584ull [H-THIN]
//   Script::EntryReissue/false/false: rows_digest 0x80ea582d7a285f56ull -> 0xd3d6f15ce920583cull, final_hash 2970596418120183524ull -> 11220111473525669975ull [H-THIN]
//   Script::EntryReissue/false/true: rows_digest 0xa4e881bd0166e308ull -> 0x945ec1e50439cea9ull, final_hash 10388992876317270182ull -> 12057658321036544371ull [H-THIN]
//   Script::EntryReissue/true/false: rows_digest 0xc01d27d0c8fd1cadull -> 0xb4bf05553414c0f6ull, final_hash 8910455723513195319ull -> 10998295444980399292ull [H-THIN]
//   Script::EntryReissue/true/true: rows_digest 0x2bf51a0396f73773ull -> 0xfafcf88fbbcb31fdull, final_hash 5882765811046345928ull -> 4518277612499075029ull [H-THIN]
//   Script::TrailReissue/false/false: rows_digest 0x27b9526d5e960dafull -> 0xc8f7abcf99019929ull, final_hash 1551066713552723293ull -> 11128545198996405094ull [H-THIN]
//   Script::TrailReissue/false/true: rows_digest 0x12bab345b4c21bdeull -> 0xa8b81e0ff7a1ed94ull, final_hash 5117488907256490505ull -> 16557720182371283228ull [H-THIN]
//   Script::TrailReissue/true/false: rows_digest 0xbae98e9f6da67e3dull -> 0x98ba7b2c66e6130bull, final_hash 1320551696866588489ull -> 16341311528503403960ull [H-THIN]
//   Script::TrailReissue/true/true: rows_digest 0x7e3565d7ef6b9c34ull -> 0xfdd8fbf5bc9ecc0aull, final_hash 12226981095802833438ull -> 15203686385562626719ull [H-THIN]
// Pinned values (2e976fb11f), recorded by this test's harvest output: 10 lines moved; the harvest owns these values, never edit one by hand.
// Integration head (7ca2baba67), harvested with engine 8825bf1cd2 (the integration head with
// PINEFORGE_L5_HARVEST on): 32 values moved (rows_digest 16 of 16, final_hash 16 of 16); the row count 60, trades_digest
// and trades moved 0 of 16. Cause: the exit and trade scratch folds of 3c6f46d159 and the provider's context.versions of
// 4b5ef3dd28; design, not a bug. The harvest owns these values, never edit one by hand.
// expectation corrected (scope-allocation hash correction, kPins rows_digest/final_hash, 32 of 32 values over 16 rows), because the removal of the scope-allocation counter fold from the broker-state hash (1b89731330; measured: green on its parent b4a3f76738, red on it) moves the hash; trades, counts and every non-hash value did not move; harvested in this test's own PINEFORGE_L5_HARVEST mode on 2cf32840b8, with private fixtures overlaid, using this test's harvest output:
//   Script::ExitReissue/false/false: rows_digest 0xb5de258afc406381ull -> 0x2928ce4a979734a7ull, final_hash 13065747784831568330ull -> 16148908129546587066ull
//   Script::ExitReissue/false/true: rows_digest 0x9d2e52d5691421d1ull -> 0xf72529ad14524173ull, final_hash 16213827458903396160ull -> 8346103333910200784ull
//   Script::ExitReissue/true/false: rows_digest 0xcf120d45f8aeddcaull -> 0x9934e05dc314c37eull, final_hash 7645780866322835415ull -> 9694573989467341521ull
//   Script::ExitReissue/true/true: rows_digest 0x73e6f1f9dcfa62e6ull -> 0x3230de7f223d049dull, final_hash 13361429895848445019ull -> 14329306428776740613ull
//   Script::FarReissue/false/false: rows_digest 0x1db822b57efd854cull -> 0x54d48ae09782027cull, final_hash 14306988471025273477ull -> 2789032978072832996ull
//   Script::FarReissue/false/true: rows_digest 0x98dbbc8f93033ac5ull -> 0x5a54d4d4af1e27baull, final_hash 307155196323944871ull -> 14603115331993033186ull
//   Script::FarReissue/true/false: rows_digest 0x57e5c095afff2355ull -> 0xdab57576f7ce2bf4ull, final_hash 11476316102419732728ull -> 4648246229601931004ull
//   Script::FarReissue/true/true: rows_digest 0x52f10317f6226fe8ull -> 0x395a21f2836e2f91ull, final_hash 4083600677535130192ull -> 15398961451156678156ull
//   Script::EntryReissue/false/false: rows_digest 0x57ffb998d3623f27ull -> 0xefe5400b3f9ad56aull, final_hash 15512588079377022917ull -> 4777481954425278686ull
//   Script::EntryReissue/false/true: rows_digest 0x0583f342dfb4f94dull -> 0x89c797b2c38f468bull, final_hash 17321673975274852757ull -> 12053707091189237294ull
//   Script::EntryReissue/true/false: rows_digest 0xc9a3dea49bff6179ull -> 0x2cbbd85581dbe2ebull, final_hash 11703987762478390726ull -> 12779666266936603746ull
//   Script::EntryReissue/true/true: rows_digest 0xd3ba17cd8a1a723eull -> 0xd333010bc6d7aeeeull, final_hash 3037570888378280735ull -> 9762694358017275943ull
//   Script::TrailReissue/false/false: rows_digest 0xaf070ccb90e1c4d5ull -> 0x9af1bd16cea45497ull, final_hash 6384581491588595509ull -> 734261575307847371ull
//   Script::TrailReissue/false/true: rows_digest 0xbe69e91cdce06716ull -> 0x0d7f23be4f54bd91ull, final_hash 13293340180440643723ull -> 10270226888033878741ull
//   Script::TrailReissue/true/false: rows_digest 0xa01e19d815592a5cull -> 0x60738e7adce6e17aull, final_hash 5426026448567275382ull -> 15921514701612994489ull
//   Script::TrailReissue/true/true: rows_digest 0x9e35870042671d7aull -> 0xd0c732e26c7a4a4cull, final_hash 6130566582003967887ull -> 15752008919799624616ull
// expectation corrected (T4's merged adapter members, kPins, 28 of 80 values), because the merged adapter members changed the measured row digests and final hashes for the reissue scenarios.
//   0x2928ce4a979734a7ull -> 0x760acbebf90d674aull
//   16148908129546587066ull -> 31691631327321696ull
//   0xf72529ad14524173ull -> 0x52876327e34fb166ull
//   8346103333910200784ull -> 10700804183453295446ull
//   0x9934e05dc314c37eull -> 0xe4e9a9ef9394c768ull
//   9694573989467341521ull -> 12837865227937817983ull
//   0x3230de7f223d049dull -> 0x648085764ee8edd7ull
//   14329306428776740613ull -> 14489021314852831035ull
//   0x54d48ae09782027cull -> 0xeb152d90ef00442eull
//   2789032978072832996ull -> 6017190380868104370ull
//   0x5a54d4d4af1e27baull -> 0x3a6299bce1f1d95dull
//   14603115331993033186ull -> 11051028164257245572ull
//   0xdab57576f7ce2bf4ull -> 0x87ab82de7ebbb999ull
//   4648246229601931004ull -> 12352954314137117350ull
//   0x395a21f2836e2f91ull -> 0x8e04d29e436622bcull
//   15398961451156678156ull -> 7639965708747233022ull
//   0xefe5400b3f9ad56aull -> 0x753cc326b650f882ull
//   4777481954425278686ull -> 285760969414701637ull
//   0x89c797b2c38f468bull -> 0x0bbb489d1170996aull
//   12053707091189237294ull -> 1781398198637380381ull
//   0x2cbbd85581dbe2ebull -> 0x7f0a8be13444c04eull
//   12779666266936603746ull -> 5378755120729931281ull
//   0xd333010bc6d7aeeeull -> 0x73398a7466d30022ull
//   9762694358017275943ull -> 7442497784977172288ull
//   0x60738e7adce6e17aull -> 0x72e6b2efe2868bafull
//   15921514701612994489ull -> 9194136997048738318ull
//   0xd0c732e26c7a4a4cull -> 0x92172da841a5fae9ull
//   15752008919799624616ull -> 15945433941664789223ull
// expectation corrected (#1265 level fill, kPins, 6 of 80 values over 2 rows), because an entry stop or limit that a later bar-magnifier sample of the bar crosses now fills at its level, not at that sample's price (measured on TradingView with owned scripts, 2026-12-05); harvested in this test's own PINEFORGE_L5_HARVEST mode on 9775b931:
//   Script::EntryReissue/false/true: rows_digest 0x43f822eaabc4250eull -> 0x55bac19eaed77059ull, final_hash 16155217861399162561ull -> 5088203951094536691ull, trades_digest 0xdc986aa5f5cc536aull -> 0xfa79a63a9a8de06aull
//   Script::EntryReissue/true/true: rows_digest 0x83cf1f029110487aull -> 0x48c5f8fc2d9c0f69ull, final_hash 17078348732981974932ull -> 14073774505658371351ull, trades_digest 0xdc986aa5f5cc536aull -> 0xfa79a63a9a8de06aull
// expectation corrected (kPins, 32 values over 16 of 16 rows), because the
// broker state fold now includes the requested exit percentage in placement
// and exit records. Trade fingerprints and both counts did not move.
// expectation corrected, derived from rules 1 and 12: in the four TrailReissue rows the first trade now leaves at 102.75, one bar later,
// because equal distances go to the low first and a new offset keeps the trail's best price; with the magnifier and no smaller bars,
// the bar's own path counts: the low first here too. The trades of the other twelve rows did not move.
// The row digests and final hashes fold the order machine's state and no longer the empty adapter tables (own record of the layout)
// expectation corrected: broker v20 -> v21 for all 16 row digests and final
// hashes, because 0ee64a896 changed the domain before the fixed execution
// input (src/engine_state_hash.cpp:78, docs/pages/abi-stability.md:810-811).
// Recorded by this test on train-1219-a, Release, 6c3d008a plus round 1.
// expectation corrected (kPins, 32 of 32 values), because a script's settings, account, orders,
// open lots and used bars are folded in another form (docs/pages/abi-stability.md, "Broker v22,
// consumer v14"): a call's id, comment and text, for one, as words and no longer as the numbers
// under which a run keeps them. Trades and both counts did not move.
// expectation corrected (rows_digest of the four TrailReissue rows), because whether a start of a trail has had
// its pause is part of the state's number. Trades, both counts and the final hashes did not move.
//   false/false: 0x54c611188ecd366f -> 0x26383b231933b6a6
//   false/true: 0x44282d73aef10f38 -> 0x17f38d304f6967b1
//   true/false: 0x860e3ba26d4fc26d -> 0x5883832bdd0374e7
//   true/true: 0xc6a84a19f95a64c2 -> 0x7aa7c2c673f238f0
const Pin kPins[] = {
    {Script::ExitReissue, false, false, 0x91be9492b5979dbbull, 60ull, 3867840961411814308ull, 0x584fc4b9ebbba609ull, 4},
    {Script::ExitReissue, false, true, 0x91368978a3b639d5ull, 60ull, 10217935297160206572ull, 0x584fc4b9ebbba609ull, 4},
    {Script::ExitReissue, true, false, 0x8c1536a39a958f30ull, 60ull, 5982851963523473241ull, 0x41e6c3b1e0481c20ull, 4},
    {Script::ExitReissue, true, true, 0x35450c4e4a79e55full, 60ull, 1167461603535444209ull, 0x41e6c3b1e0481c20ull, 4},
    {Script::FarReissue, false, false, 0x2181a79e06bc4480ull, 60ull, 18230767914944395412ull, 0x7aac154ea6a8629aull, 4},
    {Script::FarReissue, false, true, 0x7a268411864d1a9aull, 60ull, 16552988125544727052ull, 0x7aac154ea6a8629aull, 4},
    {Script::FarReissue, true, false, 0xfb41af06ddcd5da3ull, 60ull, 11332389122153354887ull, 0xfdb435b76f2571b6ull, 4},
    {Script::FarReissue, true, true, 0x5f0b2c29183e7bbbull, 60ull, 9654156731306714703ull, 0xfdb435b76f2571b6ull, 4},
    {Script::EntryReissue, false, false, 0x73dc6ee994103ad9ull, 60ull, 552525095232057559ull, 0xfa79a63a9a8de06aull, 29},
    {Script::EntryReissue, false, true, 0x338af163650250eaull, 60ull, 13399620555403297999ull, 0xfa79a63a9a8de06aull, 29},
    {Script::EntryReissue, true, false, 0x931f0fdb45fe7d34ull, 60ull, 4706762419933983225ull, 0xfa79a63a9a8de06aull, 29},
    {Script::EntryReissue, true, true, 0xf8011bf53c871d57ull, 60ull, 16680396071075556881ull, 0xfa79a63a9a8de06aull, 29},
    {Script::TrailReissue, false, false, 0x26383b231933b6a6ull, 60ull, 13438988329603266119ull, 0x8eb5bdb429f6a089ull, 3},
    {Script::TrailReissue, false, true, 0x17f38d304f6967b1ull, 60ull, 9163597686007403727ull, 0x8eb5bdb429f6a089ull, 3},
    {Script::TrailReissue, true, false, 0x5883832bdd0374e7ull, 60ull, 5140949435927615017ull, 0x8b0ddde366eb3a4cull, 3},
    {Script::TrailReissue, true, true, 0x7aa7c2c673f238f0ull, 60ull, 5423322853789658593ull, 0x8b0ddde366eb3a4cull, 3},
};

void the_scripts_produce_the_values_pinned_before_the_lane() {
    for (const Pin& pin : kPins) {
        const Observed got = observe(pin.script, pin.pooc, pin.magnifier);
        const int before = failures;
        CHECK(got.rows_digest == pin.rows_digest);
        CHECK(got.rows == pin.rows);
        CHECK(got.final_hash == pin.final_hash);
        CHECK(got.trades_digest == pin.trades_digest);
        CHECK(got.trades == pin.trades);
        CHECK(got.trades > 0);
        if (failures != before) {
            std::fprintf(stderr, "  script %s, pooc %d, magnifier %d: rows_digest 0x%016llx, final_hash %llu\n",
                         name_of(pin.script), pin.pooc ? 1 : 0, pin.magnifier ? 1 : 0,
                         static_cast<unsigned long long>(got.rows_digest),
                         static_cast<unsigned long long>(got.final_hash));
        }
    }
}

void a_reissued_exit_allocates_at_most_its_bound() {
    for (const bool magnifier : {false, true}) {
        ReissueHost host(Script::FarReissue, false);
        run(host, magnifier);
        CHECK(host.counted_calls > 20);
        const double per_call = host.counted_calls > 0
            ? static_cast<double>(host.counted) / host.counted_calls : 0.0;
        std::printf("  re-issued strategy.exit (magnifier %s): %zu allocations over %d calls, "
                    "%.2f per call (bound %zu)\n",
                    magnifier ? "on" : "off", host.counted, host.counted_calls, per_call,
                    kAllocationsPerReissue);
        CHECK(host.counted <= kAllocationsPerReissue * static_cast<std::size_t>(host.counted_calls));
    }
}
#endif

}  // namespace

int main() {
#ifdef PINEFORGE_L5_HARVEST
    for (const Script script : kScripts) {
        for (const bool pooc : {false, true}) {
            for (const bool magnifier : {false, true}) {
                const Observed got = observe(script, pooc, magnifier);
                std::printf("    {Script::%s, %s, %s, 0x%016llxull, %lluull, %lluull, "
                            "0x%016llxull, %d},\n",
                            name_of(script), pooc ? "true" : "false",
                            magnifier ? "true" : "false",
                            static_cast<unsigned long long>(got.rows_digest),
                            static_cast<unsigned long long>(got.rows),
                            static_cast<unsigned long long>(got.final_hash),
                            static_cast<unsigned long long>(got.trades_digest), got.trades);
            }
        }
    }
    return failures == 0 ? 0 : 1;
#else
    the_scripts_produce_the_values_pinned_before_the_lane();
    a_reissued_exit_allocates_at_most_its_bound();
    if (failures == 0) {
        std::printf("test_adapter_command_allocations: ok (%d checks)\n", checks);
        return 0;
    }
    std::fprintf(stderr, "test_adapter_command_allocations: %d of %d checks failed\n",
                 failures, checks);
    return 1;
#endif
}
