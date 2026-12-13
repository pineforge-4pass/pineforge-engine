// Rule 8: cancelling the old bracket restores the book before the
// opposite entry. Check the two trades separately from the legacy
// payload's field round-trip, hash and old-schema rejection.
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
template struct Access<Placements, &source::PineExecutionAdapter::placement_>;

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
            queued = pending_order_count();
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
    int queued = -1;
};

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
    if (!host.last_error().empty() || !near(host.pos_before, expected_before) || host.queued != 2) {
        std::fprintf(stderr,
                     "NOT COMPARED %s %s: error='%s'/'' pos_before=%g/%g queued=%d/2\n",
                     c.tag, c.name, host.last_error().c_str(), host.pos_before, expected_before,
                     host.queued);
        return 2;
    }

    const std::vector<ExpectedTrade> expected = {
        {"Old", "__close__Old", !c.target_is_long, 1.0},
        {"New", "__close__", c.target_is_long, 2.0},
    };
    bool ok = near(host.pos_after, c.expected_after)
        && near(host.pos_final, 0.0)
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
    std::printf("%s %s %s: pos_after=%g (expected %g) trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.tag, c.name, host.pos_after, c.expected_after,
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
