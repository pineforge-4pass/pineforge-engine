#include "p2cx_sc412_io.hpp"
#include "native_event_rows_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace sc412_source {
constexpr auto kNa = std::numeric_limits<double>::quiet_NaN();

std::vector<pineforge::Bar> tape() {
    std::vector<pineforge::Bar> result;
    for (int i = 0; i < 128; ++i)
        result.push_back({100.0, 101.0, 99.0, 100.0, 1000.0, 1736121600000LL + i * 60000LL});
    return result;
}

// Earlier goldens: re-recorded on f893eb4e using the uncached reference. The frozen
// base 6b33c47fda4e is retired: the merged adapter members
// (#1128, #1178, #1196, #1201, #1204) change source semantics and 6b33c47fda4e
// cannot build this test. Trades and equity equal the frozen-base values, so no
// outcome moved; only the broker-state hashes moved (#1196 and #1204 fold new
// state into them). expectation corrected: digests 0xd7b6d2c373c1690f ->
// 0x36dfccc888323024, final_digest 0x26efe3569ea4d9d8 -> 0xd21ba5419eb26306.
// expectation corrected (#1223): digests 0x36dfccc888323024 -> 0xacc248594523ff76,
// final_digest 0xd21ba5419eb26306 -> 0x5708b3c80fbaf2cd, because the consumer identity
// stepped to native-consumer/v10; trades and equity did not move.
struct SourceGolden {
    std::uint64_t trades, equity, digests, final_digest;
    std::uint64_t trade_count, equity_count, digest_count;
};
// expectation corrected (1 of 1 rows): digests 0x1ac3e8e0e8eb3cd3 -> 0x46ba61212093b28e,
// final_digest 0x87df40db9a318751 -> 0x6d1319e8d4f64595, because the state fold
// now includes the requested exit percentage in placement and exit records.
// Trades, equity and counts did not move.
// expectation corrected: digests 0x46ba61212093b28e -> 0xef502c8c4e11847b,
// final_digest 0x6d1319e8d4f64595 -> 0xa53b37409cffd2cb, because the state
// fold now includes the fixed order quantities and their placement state.
// expectation corrected: digests 0xef502c8c4e11847b -> 0xd9e1c41b551f4973,
// final_digest 0xa53b37409cffd2cb -> 0x6526ec6d0bd423bf, because the state
// digests fold the order machine's state.
// Trades 0xfaef911c850b9799 -> 0x7c4f830b2147c634, equity 0x23ee94bd5e8fd03a ->
// 0x6ff1f597dabfe49a and closed rows 36 -> 48 are derived from rule 9: a second
// call of one exit id takes nothing from its lot, leaving both halves for close_all.
// expectation corrected: trades 0x7c4f830b2147c634 -> 0xa89ef0ca70f831d4,
// because trade rows use the shown close name and default exit comment
// (rules :87, CHANGELOG.md:62). Equity 0x6ff1f597dabfe49a -> 0xd1b1adf8a0c1b156
// because the remaining lots are marked at the last fill (rules :256).
// Broker sequence 0x6ae257690c3e6b26 -> 0x01d46fb2547a9fa1 and final
// 0x5175cbfbcb42aea5 -> 0x532fcc7922c1919c include the new closed rows,
// broker v21 and consumer v13 (docs/pages/native-engine.md:1999, CHANGELOG.md:45).
// expectation corrected (kFrozenBasePartialFillGolden, 2 of 2 values), because a script's settings,
// account, orders, open lots and used bars are folded in another form (docs/pages/abi-stability.md,
// "Broker v22, consumer v14"): a call's id, comment and text, for one, as words and no longer as
// the numbers under which a run keeps them. Trades, equity and the counts did not move.
//   0xe12d81a9327b9e0dULL -> 0xa20ef351f4eb8649ULL
//   0x4d78e5a160cd520dULL -> 0xe166804ff464545bULL
inline constexpr std::optional<SourceGolden> kFrozenBasePartialFillGolden = SourceGolden{
    0xa89ef0ca70f831d4ULL, 0x6ed652de519165deULL, 0xa20ef351f4eb8649ULL, 0xe166804ff464545bULL,
    48, 128, 128};

template<class Tag, auto Member> struct Access { friend auto access(Tag) { return Member; } };
struct Curve { friend auto access(Curve); };
template struct Access<Curve, &pineforge::BacktestEngine::equity_curve_>;

class CacheHost final : public pineforge::source::PineStrategyHost {
public:
    CacheHost() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::FIXED);
        config.default_qty_value = 4.0;
        config.pyramiding = 2;
        config.process_orders_on_close = true;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        fixture_retain_all_events();
        set_syminfo_timezone("UTC"); set_syminfo_session("24x7"); set_syminfo_mintick(0.25);
        set_broker_state_hash_recording(true);
    }
    void on_source_bar(const pineforge::Bar&) override {
        const int index = pine_bar_index();
        // Two simultaneous openings, repeated ids and partial bracket fills.
        const int cycle = index / 10;
        if (cycle < 12) {
            const auto suffix = std::to_string(cycle % 3);
            const std::string a = "A" + suffix, b = "B" + suffix;
            if (index % 10 == 0) strategy_entry(a, true, kNa, kNa, 4.0);
            if (index % 10 == 1) strategy_entry(b, true, kNa, kNa, 4.0);
            if (index % 10 == 2 || index % 10 == 4)
                strategy_exit("half-" + a, a, 100.5, 99.5, kNa, kNa, kNa, 50.0);
            if (index % 10 == 3 || index % 10 == 5)
                strategy_exit("half-" + b, b, 100.5, 99.5, kNa, kNa, kNa, 50.0);
            if (index % 10 == 6) strategy_close_all();
        }
    }
    const auto& curve() const { return this->*access(Curve{}); }
    const auto& hashes() const { return broker_state_hashes_; }
    std::uint64_t broker_continuation() const {
        return last_script_continuation_valid_ ? last_script_continuation_hash_
                                               : execution_consumer().continuation_hash();
    }
};

// Canonical bytes of every Trade field (never object padding or string
// pointers). The frozen-base hash covers the entire stream.
std::vector<unsigned char> trades(const CacheHost& host) {
    std::vector<unsigned char> bytes;
    const auto append = [&](const auto& value) {
        const auto* p = reinterpret_cast<const unsigned char*>(&value);
        bytes.insert(bytes.end(), p, p + sizeof value);
    };
    const auto text = [&](const std::string& value) {
        const std::uint64_t size = value.size();
        append(size);
        bytes.insert(bytes.end(), value.begin(), value.end());
    };
    for (int i = 0; i < host.trade_count(); ++i) {
        const auto t = host.get_trade(i);
        append(t.entry_time); append(t.exit_time);
        append(t.entry_bar_index); append(t.exit_bar_index);
        append(t.entry_incarnation); append(t.is_long); append(t.open_at_end);
        append(t.exit_from_bracket); append(t.close_cause);
        append(t.entry_price); append(t.exit_price); append(t.qty); append(t.pnl);
        append(t.pnl_pct); append(t.commission); append(t.max_runup); append(t.max_drawdown);
        text(t.entry_id); text(t.exit_id); text(t.entry_comment); text(t.exit_comment);
    }
    return bytes;
}
void identity() {
    const auto bars = tape();
    CacheHost host;
    for (int repeat = 0; repeat < 2; ++repeat) {
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        sc412::require(host.last_error().empty(), "source run completes");
        sc412::require(host.trade_count() > 0 && !host.curve().empty() && !host.hashes().empty(),
                       "nonempty source trades, equity and digests");
        bool partial = false;
        for (int n = 0; n < host.trade_count(); ++n)
            partial = partial || (host.get_trade(n).exit_from_bracket && host.get_trade(n).qty < 4.0);
        sc412::require(partial, "partial bracket fill");
        // The low wins the tie (rules :47). The first stop sells two at
        // 99.50; the other six are still marked there, not at the 100 close.
        const auto first = host.get_trade(0);
        sc412::require(first.exit_id == "half-A0" && first.exit_comment == first.exit_id
                       && first.qty == 2.0 && first.exit_price == 99.5,
                       "first half exit uses its own name and stop price");
        sc412::require(host.curve().size() > 3 && host.curve()[3].open_profit == -3.0
                       && host.curve()[3].equity == 999996.0,
                       "first cut marks the six remaining units at the fill");
        sc412::require(host.trade_count() > 2 && host.get_trade(2).exit_id == "Close position order"
                       && host.get_trade(2).exit_comment == "Close position order",
                       "close_all uses the position name on the residual lot");
        const auto trade_bytes = trades(host);
        const SourceGolden actual{
            sc412::hash(sc412::basis, trade_bytes.data(), trade_bytes.size()),
            sc412::hash(sc412::basis, host.curve().data(), host.curve().size() * sizeof(pf_equity_point_t)),
            sc412::hash(sc412::basis, host.hashes().data(), host.hashes().size() * sizeof(std::uint64_t)),
            host.broker_state_hash(),
            static_cast<std::uint64_t>(host.trade_count()), host.curve().size(), host.hashes().size()};
        std::printf("sc412 observed source trades=%016llx equity=%016llx digests=%016llx "
                    "final_digest=%016llx counts=%llu/%llu/%llu\n",
                    static_cast<unsigned long long>(actual.trades),
                    static_cast<unsigned long long>(actual.equity),
                    static_cast<unsigned long long>(actual.digests),
                    static_cast<unsigned long long>(actual.final_digest),
                    static_cast<unsigned long long>(actual.trade_count),
                    static_cast<unsigned long long>(actual.equity_count),
                    static_cast<unsigned long long>(actual.digest_count));
        sc412::require(kFrozenBasePartialFillGolden.has_value(),
                       "BASE GOLDENS MISSING: the frozen-base source hashes must be recorded");
        const auto& expected = *kFrozenBasePartialFillGolden;
        if (actual.digests != expected.digests || actual.final_digest != expected.final_digest) {
            std::fprintf(stderr, "digests=%016llx final_digest=%016llx events_digest=%016llx"
                         " continuation=%016llx broker_continuation=%016llx\n",
                         static_cast<unsigned long long>(actual.digests),
                         static_cast<unsigned long long>(actual.final_digest),
                         static_cast<unsigned long long>(event_rows::record(host.native_events(0)).digest),
                         static_cast<unsigned long long>(host.native_continuation_hash()),
                         static_cast<unsigned long long>(host.broker_continuation()));
        }
        sc412::require(actual.trades == expected.trades && actual.equity == expected.equity
            && actual.digests == expected.digests && actual.final_digest == expected.final_digest
            && actual.trade_count == expected.trade_count && actual.equity_count == expected.equity_count
            && actual.digest_count == expected.digest_count,
            "complete trade/equity streams and every digest match BASE GOLDENS");
    }
}
} // namespace sc412_source

int main() {
    try {
        sc412_source::identity();
        std::puts("test_p2cx_sc412_source: trades/equity/digests match frozen-base goldens");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_p2cx_sc412_source: %s\n", error.what());
        return 1;
    }
}
