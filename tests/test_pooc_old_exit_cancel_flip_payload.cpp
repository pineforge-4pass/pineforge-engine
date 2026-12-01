// Verifies PlacementSnapshot::pooc_old_exit_cancel_flip round-trips through
// both the positional exit-scratch versions store and the logical exit payload
// codec:
// 1. Store rebuild between placement and fill on the legitimate POOC doubling
//    shape (k1/k2 control from test_issue_1131_reversal_size_regression.cpp):
//    pyramiding=0, position with a bracket exit, strategy.close(id),
//    strategy.cancel(<that entry's own bracket exit id>), then explicit-qty
//    opposite strategy.entry. The position after fill must still be +-2
//    (long and short); losing the flag makes it +-1.
// 2. Field-level round-trip of pooc_old_exit_cancel_flip (true and false)
//    through ExitScratchVersionsProduction, freeze_placement/freeze_pending,
//    adapter state hash, and old-schema (v1, v2) rejection.
#include <pineforge/bar.hpp>
#include <pineforge/detail/scratch_backing.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/exit_payload_readback.hpp>
#include <pineforge/source/exit_scratch.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/exit_scratch_versions_production.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
namespace pd = pineforge::detail;
namespace sd = source::detail;
using Status = pd::ScratchStatus;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1704067200000LL;
constexpr std::int64_t kStep = 900000LL;
constexpr std::size_t kPageBytes = 512;
constexpr std::size_t kArenaBytes = 1024 * kPageBytes;

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

template<class Tag, auto Member> struct Access {
    friend auto access(Tag) { return Member; }
};
struct Placements { friend auto access(Placements); };
struct PendingEntries { friend auto access(PendingEntries); };
struct RefreshPendingView { friend auto access(RefreshPendingView); };
template struct Access<Placements, &source::PineExecutionAdapter::placement_>;
template struct Access<PendingEntries, &source::PineExecutionAdapter::pending_entries_>;
template struct Access<RefreshPendingView, &source::PineExecutionAdapter::refresh_pending_view>;

struct RebuildCase {
    const char* tag;
    const char* name;
    bool target_is_long;
    double expected_after;
};

struct ExpectedTrade {
    const char* entry_id;
    const char* exit_id;
    bool is_long;
    double qty;
};

bool check_logical_placement_flag(pd::CommandScratchStore& payload_store,
                                  sd::ExitScratchContext& payload_context,
                                  std::uint64_t scope,
                                  const source::PlacementSnapshot& snapshot,
                                  const native_order::Request* request,
                                  const std::string* key,
                                  bool expected) {
    pd::ScratchHandle logical_placement = 0;
    if (sd::freeze_placement(payload_context, scope, snapshot, logical_placement) != Status::ok)
        return false;
    const auto verify_view = [&](const source::PlacementReadback& view) {
        pd::PayloadField field;
        if (view.find("pooc_old_exit_cancel_flip", field) != Status::ok) return false;
        bool actual = !expected;
        if (field.boolean_value(actual) != Status::ok) return false;
        return actual == expected;
    };
    bool ok = verify_view(source::PlacementReadback(payload_store, logical_placement));
    if (ok && request && key) {
        pd::ScratchHandle logical_pending = 0;
        if (sd::freeze_pending(payload_context, scope, *request, snapshot,
                               sd::exit_scratch_text(*key), logical_pending) != Status::ok) {
            ok = false;
        } else {
            source::PlacementReadback pending_view;
            if (source::PendingReadback(payload_store, logical_pending).placement(pending_view)
                != Status::ok) {
                ok = false;
            } else {
                ok = verify_view(pending_view);
            }
        }
    }
    if (sd::release_payload_scope(payload_context, scope) != Status::ok) return false;
    return ok;
}

class RebuildHost final : public source::PineStrategyHost {
public:
    explicit RebuildHost(const RebuildCase& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 0;
        cfg.process_orders_on_close = true;
        cfg.calc_on_order_fills = false;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const double dir = c_.target_is_long ? 1.0 : -1.0;
        if (i == 0) {
            strategy_entry("Old", !c_.target_is_long, kNaN, kNaN, 1.0);
            strategy_exit("OldX", "Old", 200.0 - dir * 50.0, 200.0 + dir * 50.0);
        }
        if (i == 1) {
            pos_before = live_position_size();
            strategy_close("Old");
            strategy_cancel("OldX");
            strategy_entry("New", c_.target_is_long, kNaN, kNaN, 1.0);
            rebuild_stored_placements();
        }
        if (i == 2) {
            pos_after = live_position_size();
            strategy_close_all();
        }
        if (i == 4) pos_final = live_position_size();
    }

    const RebuildCase& c_;
    double pos_before = kNaN;
    double pos_after = kNaN;
    double pos_final = kNaN;
    int flagged_before = 0;
    int rebuilt_pending = 0;
    int rebuilt_placements = 0;
    bool flag_after_rebuild = false;
    bool logical_readback_ok = true;
    std::string setup_error;

private:
    void rebuild_stored_placements();
};

void RebuildHost::rebuild_stored_placements() {
    auto& scratch = sd::exit_scratch(adapter_);
    auto& versions = sd::exit_scratch_versions(scratch);
    sd::ExitScratchScope scope(scratch);

    std::vector<std::byte> payload_arena(kArenaBytes);
    pd::FixedMemoryScratchBacking payload_backing(
        {payload_arena.data(), payload_arena.size()}, kPageBytes);
    pd::CommandScratchStore payload_store(
        {2, kPageBytes, 1, 1, sd::exit_payload_key_order(),
         pd::ScratchOpenMode::create_empty}, &payload_backing);
    if (payload_store.status() != Status::ok) {
        setup_error = "logical payload store failed to open";
        return;
    }
    sd::ExitScratchContext payload_context{payload_store, {"pooc-flip-rebuild", 1}};

    auto& pending = adapter_.*access(PendingEntries{});
    for (auto& entry : pending) {
        const bool before_flag = entry.snapshot.pooc_old_exit_cancel_flip;
        if (entry.snapshot.source_id == "New" && before_flag) ++flagged_before;
        if (!check_logical_placement_flag(payload_store, payload_context, 1,
                                          entry.snapshot, &entry.request,
                                          &entry.replacement_key, before_flag)) {
            logical_readback_ok = false;
        }
        const auto pending_ver = versions.pending(
            scope.scope(), std::as_const(entry.request),
            std::as_const(entry.snapshot), std::as_const(entry.replacement_key));
        entry = {};
        std::as_const(versions).pending(
            pending_ver, entry.request, entry.snapshot, entry.replacement_key);
        const auto place_ver = versions.placement(
            scope.scope(), std::as_const(entry.snapshot));
        entry.snapshot = {};
        entry.snapshot = std::as_const(versions).placement(place_ver);
        if (entry.snapshot.source_id == "New")
            flag_after_rebuild = entry.snapshot.pooc_old_exit_cancel_flip;
        ++rebuilt_pending;
    }
    (adapter_.*access(RefreshPendingView{}))();

    auto& placements = adapter_.*access(Placements{});
    std::vector<std::uint64_t> incarnations;
    placements.visit_rows([&](std::uint64_t inc, const source::PlacementSnapshot&) {
        incarnations.push_back(inc);
        return false;
    });
    for (const std::uint64_t inc : incarnations) {
        const auto& current = placements.at(inc);
        const bool before_flag = current.pooc_old_exit_cancel_flip;
        if (!check_logical_placement_flag(payload_store, payload_context, 2,
                                          current, nullptr, nullptr, before_flag)) {
            logical_readback_ok = false;
        }
        const auto ver = versions.placement(scope.scope(), current);
        auto restored = std::as_const(versions).placement(ver);
        placements.replace(inc, std::move(restored));
        ++rebuilt_placements;
    }
    if (payload_store.record_count() != 0)
        setup_error = "logical payload store retained records after release";
}

int run_rebuild_case(const RebuildCase& c) {
    const double dir = c.target_is_long ? 1.0 : -1.0;
    const auto mk = [&](int i, double o, double h, double l, double cl) {
        return Bar{o, h, l, cl, 1000.0, kStart + i * kStep};
    };
    const std::vector<Bar> bars = {
        mk(0, 200.0, 200.5, 199.5, 200.0),
        mk(1, 200.0, 200.5, 199.5, 200.0),
        mk(2, 200.0, 200.5, 199.5, 200.0),
        c.target_is_long
            ? mk(3, 199.5, 200.0, 168.0, 169.0)
            : mk(3, 200.5, 232.0, 200.0, 231.0),
        c.target_is_long
            ? mk(4, 169.0, 169.5, 168.5, 169.0)
            : mk(4, 231.0, 231.5, 230.5, 231.0),
    };
    RebuildHost host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const double expected_before = -dir * 1.0;
    if (!host.last_error().empty() || !host.setup_error.empty()
        || !near(host.pos_before, expected_before)
        || host.flagged_before != 1 || host.rebuilt_pending < 1
        || host.rebuilt_placements < 1) {
        std::fprintf(stderr,
                     "NOT COMPARED %s %s: error='%s' setup='%s' pos_before=%g (expected %g) "
                     "flagged_before=%d rebuilt_pending=%d rebuilt_placements=%d\n",
                     c.tag, c.name, host.last_error().c_str(), host.setup_error.c_str(),
                     host.pos_before, expected_before, host.flagged_before,
                     host.rebuilt_pending, host.rebuilt_placements);
        return 2;
    }

    const std::vector<ExpectedTrade> expected = {
        {"Old", "__close__Old", !c.target_is_long, 1.0},
        {"New", "__close__", c.target_is_long, 2.0},
    };
    bool ok = near(host.pos_after, c.expected_after)
        && near(host.pos_final, 0.0)
        && host.flag_after_rebuild
        && host.logical_readback_ok
        && host.closed_trade_count() == expected.size();
    if (ok) {
        for (std::size_t idx = 0; idx < expected.size(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            const ExpectedTrade& want = expected[idx];
            if (got.entry_id != want.entry_id || got.exit_id != want.exit_id
                || got.is_long != want.is_long || !near(got.qty, want.qty)) {
                ok = false;
                break;
            }
        }
    }
    std::printf("%s %s %s: pos_after=%g (expected %g) flag_after_rebuild=%d "
                "logical_readback=%d trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.tag, c.name, host.pos_after, c.expected_after,
                host.flag_after_rebuild ? 1 : 0, host.logical_readback_ok ? 1 : 0,
                host.closed_trade_count(), expected.size());
    if (!ok) {
        for (std::size_t idx = 0; idx < host.closed_trade_count(); ++idx) {
            const Trade got = host.get_trade(static_cast<int>(idx));
            std::printf("  got[%zu]: entry=%s exit=%s side=%s qty=%g\n", idx,
                        got.entry_id.c_str(), got.exit_id.c_str(),
                        got.is_long ? "long" : "short", got.qty);
        }
    }
    return ok ? 0 : 1;
}

int run_field_roundtrip_row() {
    std::vector<std::byte> version_arena(kArenaBytes);
    pd::FixedMemoryScratchBacking version_backing(
        {version_arena.data(), version_arena.size()}, kPageBytes);
    sd::ExitScratchOrderStats order;
    pd::CommandScratchStore version_store(
        {2, kPageBytes, 1, 1, sd::exit_scratch_key_order(&order),
         pd::ScratchOpenMode::create_empty}, &version_backing);
    std::vector<std::byte> payload_arena(kArenaBytes);
    pd::FixedMemoryScratchBacking payload_backing(
        {payload_arena.data(), payload_arena.size()}, kPageBytes);
    pd::CommandScratchStore payload_store(
        {2, kPageBytes, 1, 1, sd::exit_payload_key_order(),
         pd::ScratchOpenMode::create_empty}, &payload_backing);
    if (version_store.status() != Status::ok || payload_store.status() != Status::ok) {
        std::fprintf(stderr, "NOT COMPARED field-roundtrip: store open failed\n");
        return 2;
    }
    sd::ExitScratchVersionsProduction versions(version_store);
    sd::ExitScratchContext payload_context{payload_store, {"pooc-flip-field", 1}};

    source::PineExecutionAdapter adapter;
    auto& placements = adapter.*access(Placements{});
    source::PlacementSnapshot snapshot;
    snapshot.family = source::PineOrderFamily::Entry;
    snapshot.source_id = "New";
    snapshot.requested_qty = 1.0;
    snapshot.command_sequence = 23;
    placements.try_emplace(1, snapshot);
    auto& live = placements.at(1);
    const auto hash = [&] {
        BrokerStateHashSink sink;
        adapter.hash_state(sink);
        return sink.h;
    };

    bool ok = true;
    const auto check = [&](const char* label, bool condition) {
        if (!condition) {
            std::printf("FAIL field-roundtrip: %s\n", label);
            ok = false;
        }
    };

    for (const bool expected : {true, false}) {
        const std::uint64_t scope = expected ? 1 : 2;
        live.pooc_old_exit_cancel_flip = expected;
        const auto frozen_hash = hash();

        native_order::Request request;
        request.intent = native_order::Transact{1.0};
        request.label = "New";
        std::string key = "New";
        const auto version = versions.placement(scope, live);
        const auto pending_version = versions.pending(scope, request, live, key);
        check("logical placement and pending readback preserve pooc_old_exit_cancel_flip",
              check_logical_placement_flag(payload_store, payload_context, scope,
                                           live, &request, &key, expected));

        live.pooc_old_exit_cancel_flip = !expected;
        check("flag changes adapter hash", hash() != frozen_hash);

        const auto restored = versions.placement(version);
        check("production placement restores pooc_old_exit_cancel_flip",
              restored.pooc_old_exit_cancel_flip == expected);
        live = restored;
        check("production placement restore reproduces adapter hash",
              hash() == frozen_hash);

        native_order::Request restored_req;
        source::PlacementSnapshot restored_pending;
        restored_pending.pooc_old_exit_cancel_flip = !expected;
        std::string restored_key;
        std::as_const(versions).pending(
            pending_version, restored_req, restored_pending, restored_key);
        check("production pending restores pooc_old_exit_cancel_flip",
              restored_pending.pooc_old_exit_cancel_flip == expected);
        check("production pending restores request label", restored_req.label == "New");
        check("production pending restores key", restored_key == "New");
        live.pooc_old_exit_cancel_flip = !expected;
        live = restored_pending;
        check("production pending restore reproduces adapter hash",
              hash() == frozen_hash);

        pd::ScratchRecordInfo info{};
        if (version_store.point(version, info) != Status::ok
            || info.value_bytes < sizeof(std::uint64_t)) {
            std::fprintf(stderr, "NOT COMPARED field-roundtrip: record inspect failed\n");
            return 2;
        }
        std::vector<std::byte> saved_key(static_cast<std::size_t>(info.key_bytes));
        std::vector<std::byte> old_header(static_cast<std::size_t>(info.value_bytes));
        if (version_store.read(version, pd::ScratchField::key, 0,
                               {saved_key.data(), saved_key.size()}) != Status::ok
            || version_store.read(version, pd::ScratchField::value, 0,
                                  {old_header.data(), old_header.size()}) != Status::ok) {
            std::fprintf(stderr, "NOT COMPARED field-roundtrip: record read failed\n");
            return 2;
        }
        for (const std::uint8_t old_schema : {std::uint8_t{1}, std::uint8_t{2}}) {
            old_header[0] = std::byte{old_schema};
            for (std::size_t i = 1; i < sizeof(std::uint64_t); ++i)
                old_header[i] = std::byte{0};
            pd::ScratchHandle incompatible = 0;
            if (version_store.begin() != Status::ok
                || version_store.put(
                    pd::ScratchSpanSource({saved_key.data(), saved_key.size()}),
                    pd::ScratchSpanSource({old_header.data(), old_header.size()}),
                    incompatible) != Status::ok
                || version_store.commit(pd::ScratchDurability::buffered) != Status::ok) {
                std::fprintf(stderr, "NOT COMPARED field-roundtrip: old-schema write failed\n");
                return 2;
            }
            bool rejected = false;
            try {
                (void)versions.placement(incompatible);
            } catch (const sd::ExitScratchError& error) {
                rejected = error.status() == Status::corrupt;
            }
            check(old_schema == 1 ? "schema v1 record rejected" : "schema v2 record rejected",
                  rejected);
        }

        versions.release_scope(scope);
        versions.check_teardown_failure();
    }
    check("version store scopes released", version_store.record_count() == 0);
    check("payload store scopes released", payload_store.record_count() == 0);
    std::printf("%s field-roundtrip: pooc_old_exit_cancel_flip true/false and schema rejection\n",
                ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const RebuildCase cases[] = {
        {"k1-rebuild", "pooc-old-exit-cancel-flip-rebuild-short-to-long", true, 2.0},
        {"k2-rebuild", "pooc-old-exit-cancel-flip-rebuild-long-to-short", false, -2.0},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_rebuild_case(c);
        if (rc > status) status = rc;
    }
    const int field_rc = run_field_roundtrip_row();
    if (field_rc > status) status = field_rc;
    return status;
}
