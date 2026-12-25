// SPDX-License-Identifier: Apache-2.0
#if defined(PF_TEST_ORDER_EVENTS_PINE_PLUGIN)

#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <limits>
#include <string>

namespace {

class PineAnchoredOrderEventsStrategy final : public pineforge::source::PineStrategyHost {
public:
    PineAnchoredOrderEventsStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar&) override {
        const double kNaN = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 1) {
            strategy_entry("L", true, kNaN, kNaN, kNaN, "pine_entry");
            strategy_exit("X", "L", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0,
                          "tp_sl", kNaN, {}, 100.0, 50.0);
        }
    }
};

} // namespace

extern "C" {
PF_API void* strategy_create(const char*) {
    try {
        return new PineAnchoredOrderEventsStrategy;
    } catch (...) {
        return nullptr;
    }
}
PF_API void strategy_free(void* s) { delete static_cast<PineAnchoredOrderEventsStrategy*>(s); }
PF_API void strategy_set_input(void* s, const char* key, const char* value) {
    static_cast<PineAnchoredOrderEventsStrategy*>(s)->set_input(key, value);
}
PF_API void strategy_set_override(void*, const char*, const char*) {}
PF_API void run_backtest(void* s, pineforge::Bar* bars, int n, pineforge::ReportC* out) {
    auto* strategy = static_cast<PineAnchoredOrderEventsStrategy*>(s);
    strategy->run(bars, n);
    strategy->fill_report(out);
}
PF_API void run_backtest_full(void* s, pineforge::Bar* bars, int n, const char* input_tf,
                              const char* script_tf, int magnifier, int samples, int distribution,
                              pineforge::ReportC* out) {
    auto* strategy = static_cast<PineAnchoredOrderEventsStrategy*>(s);
    strategy->run(bars, n, input_tf ? input_tf : "", script_tf ? script_tf : "", magnifier != 0,
                  samples, static_cast<pineforge::MagnifierDistribution>(distribution));
    strategy->fill_report(out);
}
PF_API void report_free(pineforge::ReportC* out) { pineforge::BacktestEngine::free_report(out); }
PF_API int native_order_events_pine_abi_version() { return pf_abi_version(); }
}

#else

#include <pineforge/native_host.hpp>

#include <cassert>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace {

// Any finite number is a price. A limit at infinity is refused.
constexpr double kNoPrice = std::numeric_limits<double>::infinity();

pineforge::native_order::Request make_transact(const char* label, const char* comment,
                                               double signed_units,
                                               pineforge::native_order::Trigger trigger) {
    pineforge::native_order::Request req;
    pineforge::native_order::Transact t{};
    t.signed_units = signed_units;
    req.intent = t;
    req.label = label;
    req.comment = comment;
    req.trigger = trigger;
    return req;
}

class OrderEventsStrategy final : public pineforge::NativeStrategyHost {
public:
    void on_native_run_begin() override {
        limit_handle_.reset();
        stop_handle_.reset();
        aux_handle_1_.reset();
        aux_handle_2_.reset();
        aux_handle_3_.reset();
        fill_rep_target_.reset();
        oca_win_applied_ordinal_ = 0;
    }

    void on_native_applied(const pineforge::native_order::ExecutionAppliedEvent& ev,
                           const pineforge::NativeDecisionContext&) override {
        if (ev.definition && ev.definition->request.label == "oca_win") {
            oca_win_applied_ordinal_ = ev.ordinal;
        }
        if (ev.definition && ev.definition->request.label == "fill_trigger") {
            pineforge::native_order::Limit bad_sub{};
            bad_sub.price = kNoPrice;
            const auto rsub = submit(make_transact(
                "fill_bad_submit", "submit reject at fill", 1.0, bad_sub));
            assert(rsub.status == pineforge::native_order::SubmitStatus::Rejected);

            assert(fill_rep_target_.has_value());
            pineforge::native_order::Limit bad_rep{};
            bad_rep.price = kNoPrice;
            const auto rrep = replace(
                *fill_rep_target_,
                make_transact("fill_bad_replace", "replace reject at fill", 1.0, bad_rep));
            assert(rrep.status == pineforge::native_order::ReplaceStatus::ReplaceRejected);

            const auto can = cancel(*fill_rep_target_);
            assert(can.status == pineforge::native_order::CancelStatus::Cancelled);
            fill_rep_target_.reset();
        }
    }

    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext& ctx) override {
        const int idx = ctx.coordinate.interval_index;
        if (bar.open >= 500.0) {
            if (idx == 1) {
                // A limit reached at the next open can cancel its group.
                auto trig = make_transact(
                    "fill_trigger", "trigger fill at bar 2 open", 1.0,
                    pineforge::native_order::Limit{bar.open});
                trig.group = pineforge::native_order::Member{
                    std::uint64_t{31}, 1, pineforge::native_order::GroupEffect::Cancel};
                const auto r1 = submit(trig);
                assert(r1.status == pineforge::native_order::SubmitStatus::Accepted);

                pineforge::native_order::Limit oca_lim{};
                oca_lim.price = 450.0;
                auto sib = make_transact("fill_oca_sib", "oca cancelled at fill", 1.0, oca_lim);
                sib.group = pineforge::native_order::Member{
                    std::uint64_t{31}, 2, pineforge::native_order::GroupEffect::Cancel};
                const auto r2 = submit(sib);
                assert(r2.status == pineforge::native_order::SubmitStatus::Accepted);

                pineforge::native_order::Limit rep_lim{};
                rep_lim.price = 450.0;
                const auto r3 = submit(make_transact(
                    "fill_rep_target", "target for fill-point replace/cancel", 1.0, rep_lim));
                assert(r3.status == pineforge::native_order::SubmitStatus::Accepted && r3.handle);
                fill_rep_target_ = r3.handle;
            }
            return;
        }
        if (bar.open >= 400.0) {
            constexpr double kLargeLot = 100000.3;
            const double three_lots = (kLargeLot + kLargeLot) + kLargeLot;
            if (idx == 1) {
                for (int i = 1; i <= 4; ++i) {
                    const std::string lbl = "lot_" + std::to_string(i);
                    const auto res = submit(make_transact(
                        lbl.c_str(), "large lot", kLargeLot, pineforge::native_order::Market{}));
                    assert(res.status == pineforge::native_order::SubmitStatus::Accepted);
                }
            } else if (idx == 2) {
                // One sale spends three lots in total. A priced exit plan
                // would request that amount separately on each of the four.
                auto ex1 = make_transact("large_exit_1", "close three non-dyadic lots",
                                         -three_lots, pineforge::native_order::Limit{bar.open});
                ex1.group = pineforge::native_order::Member{
                    std::uint64_t{21}, 1, pineforge::native_order::GroupEffect::Cancel};
                const auto r1 = submit(ex1);
                assert(r1.status == pineforge::native_order::SubmitStatus::Accepted);

                auto oca_sib = make_transact("large_oca_sib", "oca sibling cancelled after exit 1",
                                             -kLargeLot, pineforge::native_order::Limit{450.0});
                oca_sib.group = pineforge::native_order::Member{
                    std::uint64_t{21}, 2, pineforge::native_order::GroupEffect::Cancel};
                const auto r2 = submit(oca_sib);
                assert(r2.status == pineforge::native_order::SubmitStatus::Accepted);

                pineforge::native_order::Request ex2;
                ex2.intent = pineforge::native_order::Flatten{};
                ex2.label = "large_exit_2";
                ex2.comment = "close fourth non-dyadic lot";
                // The high follows the open and reaches the remaining lot.
                ex2.trigger = pineforge::native_order::Limit{bar.high};
                const auto r3 = submit(ex2);
                assert(r3.status == pineforge::native_order::SubmitStatus::Accepted);
            }
            return;
        }
        if (bar.open >= 300.0) {
            if (idx == 1) {
                pineforge::native_order::Request flat_noop;
                flat_noop.intent = pineforge::native_order::Flatten{};
                flat_noop.label = "flat_noop";
                flat_noop.comment = "flatten while flat";
                flat_noop.trigger = pineforge::native_order::Market{};
                const auto fn = submit(flat_noop);
                assert(fn.status == pineforge::native_order::SubmitStatus::Accepted);

                const auto ent = submit(make_transact(
                    "anc_entry", "anchored parent", 2.0, pineforge::native_order::Market{}));
                assert(ent.status == pineforge::native_order::SubmitStatus::Accepted && ent.handle);

                pineforge::native_order::Request tp;
                tp.intent = pineforge::native_order::Reduce{
                    pineforge::native_order::OwnerOpenedUnits{}};
                tp.label = "anc_tp";
                tp.comment = "anchored take profit";
                tp.trigger = pineforge::native_order::Limit{0.0};
                tp.owner = pineforge::native_order::WaitForApplied{
                    *ent.handle,
                    pineforge::native_order::NativeArmVisibility::PendingUntilArmed,
                    pineforge::native_order::NativeArmFirstMatch::AfterArmPrint,
                    pineforge::native_order::NativeArmScope::OwnerLot};
                tp.group = pineforge::native_order::Member{
                    std::uint64_t{11}, 1, pineforge::native_order::GroupEffect::Cancel};
                tp.anchor = pineforge::native_order::FromOwnerFill{
                    100.0, true, pineforge::native_order::NativeAnchorRounding::Directional};
                const auto tpr = submit(tp);
                assert(tpr.status == pineforge::native_order::SubmitStatus::Accepted);

                pineforge::native_order::Request sl;
                sl.intent = pineforge::native_order::Reduce{
                    pineforge::native_order::OwnerOpenedUnits{}};
                sl.label = "anc_sl";
                sl.comment = "anchored stop loss";
                sl.trigger = pineforge::native_order::Stop{0.0};
                sl.owner = pineforge::native_order::WaitForApplied{
                    *ent.handle,
                    pineforge::native_order::NativeArmVisibility::PendingUntilArmed,
                    pineforge::native_order::NativeArmFirstMatch::AfterArmPrint,
                    pineforge::native_order::NativeArmScope::OwnerLot};
                sl.group = pineforge::native_order::Member{
                    std::uint64_t{11}, 2, pineforge::native_order::GroupEffect::Cancel};
                sl.anchor = pineforge::native_order::FromOwnerFill{
                    -50.0, true, pineforge::native_order::NativeAnchorRounding::Directional};
                const auto slr = submit(sl);
                assert(slr.status == pineforge::native_order::SubmitStatus::Accepted);
            } else if (idx == 3) {
                pineforge::native_order::Request rev;
                rev.intent = pineforge::native_order::ReverseTo{-1.0};
                rev.label = "rev_to_short";
                rev.comment = "reverse_to short";
                rev.trigger = pineforge::native_order::Market{};
                const auto rrev = submit(rev);
                assert(rrev.status == pineforge::native_order::SubmitStatus::Accepted);

                pineforge::native_order::Request stplim = make_transact(
                    "stp_lim_buy", "stop limit resting", 1.0,
                    pineforge::native_order::StopLimit{305.0, 306.0});
                const auto rsl = submit(stplim);
                assert(rsl.status == pineforge::native_order::SubmitStatus::Accepted && rsl.handle);
                aux_handle_1_ = rsl.handle;

                pineforge::native_order::Trail tr{};
                tr.offset = 5.0;
                tr.arm_price = 290.0;
                // Nothing is held here. A trail that names its units "waits for no lot"
                // (docs/pages/native-engine.md, "Brackets and trailing"), so it rests until
                // the cancel. A Reduce would find no lot at its first turn and end there.
                pineforge::native_order::Request tr_req = make_transact(
                    "trail_buy", "resting trail", 1.0, tr);
                const auto rtr = submit(tr_req);
                assert(rtr.status == pineforge::native_order::SubmitStatus::Accepted && rtr.handle);
                aux_handle_2_ = rtr.handle;

                pineforge::native_order::Request sz;
                pineforge::native_order::Sized sized{};
                sized.side = pineforge::native_order::Side::Long;
                sized.basis = pineforge::native_order::CashValue{300.0};
                sz.intent = sized;
                sz.label = "sized_buy";
                sz.comment = "cash sized limit";
                sz.trigger = pineforge::native_order::Limit{250.0};
                const auto rsz = submit(sz);
                assert(rsz.status == pineforge::native_order::SubmitStatus::Accepted && rsz.handle);
                aux_handle_3_ = rsz.handle;
            } else if (idx == 4) {
                if (aux_handle_1_) {
                    const auto c1 = cancel(*aux_handle_1_);
                    assert(c1.status == pineforge::native_order::CancelStatus::Cancelled);
                    aux_handle_1_.reset();
                }
                if (aux_handle_2_) {
                    const auto c2 = cancel(*aux_handle_2_);
                    assert(c2.status == pineforge::native_order::CancelStatus::Cancelled);
                    aux_handle_2_.reset();
                }
                if (aux_handle_3_) {
                    const auto c3 = cancel(*aux_handle_3_);
                    assert(c3.status == pineforge::native_order::CancelStatus::Cancelled);
                    aux_handle_3_.reset();
                }
            }
            return;
        }
        if (bar.open >= 190.0) {
            if (idx == 1) {
                auto win = make_transact(
                    "oca_win", "oca winner", 1.0, pineforge::native_order::Limit{bar.open});
                win.group = pineforge::native_order::Member{
                    std::uint64_t{7}, 1, pineforge::native_order::GroupEffect::Cancel};
                const auto wres = submit(win);
                assert(wres.status == pineforge::native_order::SubmitStatus::Accepted);

                pineforge::native_order::Limit lim{};
                lim.price = 190.0;
                auto lose = make_transact("oca_lose", "oca sibling", 1.0, lim);
                lose.group = pineforge::native_order::Member{
                    std::uint64_t{7}, 2, pineforge::native_order::GroupEffect::Cancel};
                const auto lres = submit(lose);
                assert(lres.status == pineforge::native_order::SubmitStatus::Accepted);

                const auto sres = submit(make_transact(
                    "user_stop", "user cancel stop", -1.0, pineforge::native_order::Stop{180.0}));
                assert(sres.status == pineforge::native_order::SubmitStatus::Accepted && sres.handle);
                stop_handle_ = sres.handle;
            } else if (idx == 2) {
                assert(oca_win_applied_ordinal_ > 0);
                assert(stop_handle_.has_value());
                const auto can = cancel(*stop_handle_);
                assert(can.status == pineforge::native_order::CancelStatus::Cancelled);
                stop_handle_.reset();

                pineforge::native_order::Request flat;
                flat.intent = pineforge::native_order::Flatten{};
                flat.label = "after_oca";
                flat.comment = std::to_string(oca_win_applied_ordinal_);
                flat.trigger = pineforge::native_order::Market{};
                const auto ex = submit(flat);
                assert(ex.status == pineforge::native_order::SubmitStatus::Accepted);
            }
            return;
        }
        if (idx == 1) {
            const auto mkt = submit(make_transact(
                "mkt_entry", "open market", 1.0, pineforge::native_order::Market{}));
            assert(mkt.status == pineforge::native_order::SubmitStatus::Accepted);

            pineforge::native_order::Limit lim{};
            lim.price = 95.0;
            const auto lres = submit(make_transact("lim_entry", "resting limit", 1.0, lim));
            assert(lres.status == pineforge::native_order::SubmitStatus::Accepted && lres.handle);
            limit_handle_ = lres.handle;

            const auto sres = submit(make_transact(
                "stp_order", "resting stop", -1.0, pineforge::native_order::Stop{90.0}));
            assert(sres.status == pineforge::native_order::SubmitStatus::Accepted && sres.handle);
            stop_handle_ = sres.handle;
        } else if (idx == 2) {
            assert(limit_handle_.has_value());
            pineforge::native_order::Limit lim{};
            lim.price = 97.0;
            const auto rep = replace(
                *limit_handle_, make_transact("lim_entry", "replaced limit", 1.0, lim));
            assert(rep.status == pineforge::native_order::ReplaceStatus::Replaced && rep.successor);
            limit_handle_ = rep.successor;

            pineforge::native_order::Limit bad_rep{};
            bad_rep.price = kNoPrice;
            const auto rrej = replace(
                *limit_handle_, make_transact("lim_entry", "invalid replace price", 1.0, bad_rep));
            assert(rrej.status == pineforge::native_order::ReplaceStatus::ReplaceRejected);
        } else if (idx == 3) {
            assert(stop_handle_.has_value());
            const auto can = cancel(*stop_handle_);
            assert(can.status == pineforge::native_order::CancelStatus::Cancelled);
            stop_handle_.reset();
        } else if (idx == 4) {
            pineforge::native_order::Limit bad{};
            bad.price = kNoPrice;
            const auto rej = submit(make_transact("bad_limit", "invalid limit price", 1.0, bad));
            assert(rej.status != pineforge::native_order::SubmitStatus::Accepted);

            const auto cap = submit(make_transact(
                "cap_entry", "exceeds max units", 10.0, pineforge::native_order::Market{}));
            assert(cap.status == pineforge::native_order::SubmitStatus::Accepted);
        } else if (idx == 5) {
            const auto rev = submit(make_transact(
                "rev_short", "reverse to short", -3.0, pineforge::native_order::Market{}));
            assert(rev.status == pineforge::native_order::SubmitStatus::Accepted);
        } else if (idx == 6) {
            pineforge::native_order::Request flat;
            flat.intent = pineforge::native_order::Flatten{};
            flat.label = "mkt_exit";
            flat.comment = "close all";
            flat.trigger = pineforge::native_order::Market{};
            const auto ex = submit(flat);
            assert(ex.status == pineforge::native_order::SubmitStatus::Accepted);
        }
    }

private:
    std::optional<pineforge::native_order::RequestHandle> limit_handle_;
    std::optional<pineforge::native_order::RequestHandle> stop_handle_;
    std::optional<pineforge::native_order::RequestHandle> aux_handle_1_;
    std::optional<pineforge::native_order::RequestHandle> aux_handle_2_;
    std::optional<pineforge::native_order::RequestHandle> aux_handle_3_;
    std::optional<pineforge::native_order::RequestHandle> fill_rep_target_;
    std::uint64_t oca_win_applied_ordinal_ = 0;
};

} // namespace

#ifdef PF_TEST_ORDER_EVENTS_PLUGIN

extern "C" {
PF_API void* strategy_create(const char*) {
    try {
        return new OrderEventsStrategy;
    } catch (...) {
        return nullptr;
    }
}
PF_API void strategy_free(void* s) { delete static_cast<OrderEventsStrategy*>(s); }
PF_API void strategy_set_input(void*, const char*, const char*) {}
PF_API void strategy_set_override(void*, const char*, const char*) {}
PF_API void run_backtest(void* s, pineforge::Bar* bars, int n, pineforge::ReportC* out) {
    auto* strategy = static_cast<OrderEventsStrategy*>(s);
    strategy->run(bars, n);
    strategy->fill_report(out);
}
PF_API void run_backtest_full(void* s, pineforge::Bar* bars, int n, const char* input_tf,
                              const char* script_tf, int magnifier, int samples, int distribution,
                              pineforge::ReportC* out) {
    auto* strategy = static_cast<OrderEventsStrategy*>(s);
    strategy->run(bars, n, input_tf ? input_tf : "", script_tf ? script_tf : "", magnifier != 0,
                  samples, static_cast<pineforge::MagnifierDistribution>(distribution));
    strategy->fill_report(out);
}
PF_API void report_free(pineforge::ReportC* out) { pineforge::BacktestEngine::free_report(out); }
PF_API int native_order_events_abi_version() { return pf_abi_version(); }
}

#else

#include "json.hpp"
#include "order_events.hpp"
#ifdef PF_TEST_HAS_SOURCE_LAYER
#include "../src/live_report.hpp"
#include <pineforge/source/pine_strategy_host.hpp>
#endif

#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace no = pineforge::native_order;
using pineforge::live::Event;
using pineforge::live::Json;
using pineforge::live::OrderEventTracker;
using pineforge::live::PreparedFillAction;
using pineforge::live::parse_json;

no::Request make_test_request(const char* label, double signed_units = 1.0,
                              no::Trigger trigger = no::Market{}) {
    no::Request req;
    no::Transact t{};
    t.signed_units = signed_units;
    req.intent = t;
    req.label = label;
    req.comment = "unit";
    req.trigger = trigger;
    return req;
}

no::DefinitionRef make_test_def(std::uint64_t inc, std::uint64_t ord, std::int64_t ts,
                                const no::Request& req,
                                std::optional<std::uint64_t> pred_inc = std::nullopt) {
    auto def = std::make_shared<no::RequestDefinition>();
    def->handle.incarnation = inc;
    def->request = req;
    def->birth.acceptance_ordinal = ord;
    def->birth.decision_time_lower_bound = ts;
    if (pred_inc) {
        no::RequestHandle pred{};
        pred.incarnation = *pred_inc;
        def->predecessor = pred;
    }
    return def;
}

pineforge::NativeMarketEvent make_cmd_event(std::uint64_t ordinal, no::CommandEvent cmd) {
    pineforge::NativeMarketEvent m{};
    m.kind = pineforge::NativeEventKind::Command;
    m.ordinal = ordinal;
    m.command = std::move(cmd);
    return m;
}

PreparedFillAction make_fill(const std::string& id, bool is_entry, double qty,
                             std::uint64_t entry_inc) {
    Event ev;
    ev.id = id;
    ev.payload = Json::object({
        {"event", Json::string("order_action")},
        {"event_id", Json::string(id)},
        {"schema_version", Json::string("pineforge-native-order-action/v1")},
    }).dump();
    ev.target_id = std::nullopt;
    ev.delivery_id = id;
    return PreparedFillAction{is_entry, qty, entry_inc, std::move(ev)};
}

template <class Fn>
void expect_refusal(Fn&& fn, const char* expected_substr) {
    bool threw = false;
    try {
        fn();
    } catch (const std::runtime_error& e) {
        const std::string msg = e.what();
        assert(msg.rfind("order-events: ", 0) == 0);
        assert(msg.find(expected_substr) != std::string::npos);
        threw = true;
    }
    assert(threw);
}

void drain_one(const std::vector<pineforge::NativeMarketEvent>& events,
               const std::vector<PreparedFillAction>& fills,
               std::vector<Event>& out) {
    OrderEventTracker tracker;
    tracker.drain_events(events, 60000, fills, 1, "dep", "strat", "TEST:MOCK", "1", out);
}

void test_refusals_fail_closed() {
    // Missing definition on AcceptedEvent -> named refusal (not silent skip).
    expect_refusal([] {
        no::AcceptedEvent ev{};
        ev.ordinal = 1;
        std::vector<Event> out;
        drain_one({make_cmd_event(1, ev)}, {}, out);
    }, "AcceptedEvent missing definition");

    // Zero ordinal on AcceptedEvent.
    expect_refusal([] {
        no::AcceptedEvent ev{};
        ev.ordinal = 0;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("a"));
        std::vector<Event> out;
        drain_one({make_cmd_event(0, ev)}, {}, out);
    }, "AcceptedEvent has zero ordinal");

    // Zero incarnation on AcceptedEvent.
    expect_refusal([] {
        no::AcceptedEvent ev{};
        ev.ordinal = 1;
        ev.definition = make_test_def(0, 1, 60000, make_test_request("a"));
        std::vector<Event> out;
        drain_one({make_cmd_event(1, ev)}, {}, out);
    }, "AcceptedEvent has zero incarnation");

    // Command market event with empty command payload.
    expect_refusal([] {
        pineforge::NativeMarketEvent m{};
        m.kind = pineforge::NativeEventKind::Command;
        m.ordinal = 2;
        std::vector<Event> out;
        drain_one({m}, {}, out);
    }, "missing payload");

    // Unknown NativeEventKind.
    expect_refusal([] {
        pineforge::NativeMarketEvent m{};
        m.kind = static_cast<pineforge::NativeEventKind>(99);
        m.ordinal = 3;
        std::vector<Event> out;
        drain_one({m}, {}, out);
    }, "unknown NativeEventKind");

    // Missing predecessor_definition / successor_definition on ReplacedEvent.
    expect_refusal([] {
        no::ReplacedEvent ev{};
        ev.ordinal = 4;
        ev.successor_definition = make_test_def(2, 4, 60000, make_test_request("r"), 1);
        std::vector<Event> out;
        drain_one({make_cmd_event(4, ev)}, {}, out);
    }, "ReplacedEvent missing predecessor_definition");

    expect_refusal([] {
        no::ReplacedEvent ev{};
        ev.ordinal = 4;
        ev.predecessor_definition = make_test_def(1, 1, 60000, make_test_request("r"));
        std::vector<Event> out;
        drain_one({make_cmd_event(4, ev)}, {}, out);
    }, "ReplacedEvent missing successor_definition");

    // Missing live_definition on ReplaceRejectedEvent.
    expect_refusal([] {
        no::ReplaceRejectedEvent ev{};
        ev.ordinal = 5;
        ev.attempted = make_test_request("rr");
        ev.reason = no::RequestRejectReason::InvalidTrigger;
        std::vector<Event> out;
        drain_one({make_cmd_event(5, ev)}, {}, out);
    }, "ReplaceRejectedEvent missing live_definition");

    // Missing definition on CancelledEvent / MatchRejectedEvent / ExecutionAppliedEvent.
    expect_refusal([] {
        no::CancelledEvent ev{};
        ev.ordinal = 6;
        ev.reason = no::CancelReason::User;
        std::vector<Event> out;
        drain_one({make_cmd_event(6, ev)}, {}, out);
    }, "CancelledEvent missing definition");

    expect_refusal([] {
        no::MatchRejectedEvent ev{};
        ev.ordinal = 7;
        ev.reason = no::MatchRejectReason::MaxAbsUnits;
        std::vector<Event> out;
        drain_one({make_cmd_event(7, ev)}, {}, out);
    }, "MatchRejectedEvent missing definition");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 8;
        std::vector<Event> out;
        drain_one({make_cmd_event(8, ev)}, {}, out);
    }, "ExecutionAppliedEvent missing definition");

    // Nonfinite opened_units and negative/nonfinite closed_units on ExecutionAppliedEvent -> named refusal.
    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 81;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("inf_open"));
        ev.opened_units = std::numeric_limits<double>::infinity();
        std::vector<Event> out;
        drain_one({make_cmd_event(81, ev)}, {}, out);
    }, "ExecutionAppliedEvent has invalid opened_units");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 82;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("ninf_open"));
        ev.opened_units = -std::numeric_limits<double>::infinity();
        std::vector<Event> out;
        drain_one({make_cmd_event(82, ev)}, {}, out);
    }, "ExecutionAppliedEvent has invalid opened_units");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 83;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("nan_open"));
        ev.opened_units = std::numeric_limits<double>::quiet_NaN();
        std::vector<Event> out;
        drain_one({make_cmd_event(83, ev)}, {}, out);
    }, "ExecutionAppliedEvent has invalid opened_units");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 84;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("neg_close"));
        ev.closed_units = -1.0;
        std::vector<Event> out;
        drain_one({make_cmd_event(84, ev)}, {}, out);
    }, "ExecutionAppliedEvent has invalid closed_units");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 85;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("nan_close"));
        ev.closed_units = std::numeric_limits<double>::quiet_NaN();
        std::vector<Event> out;
        drain_one({make_cmd_event(85, ev)}, {}, out);
    }, "ExecutionAppliedEvent has invalid closed_units");

    // Unknown reason enum codes -> named refusal, never "code_<N>".
    expect_refusal([] {
        no::RejectedEvent ev{};
        ev.ordinal = 9;
        ev.request = make_test_request("bad_submit_code");
        ev.reason = static_cast<no::RequestRejectReason>(99);
        std::vector<Event> out;
        drain_one({make_cmd_event(9, ev)}, {}, out);
    }, "unknown RequestRejectReason");

    expect_refusal([] {
        no::ReplaceRejectedEvent ev{};
        ev.ordinal = 10;
        ev.live_definition = make_test_def(1, 1, 60000, make_test_request("live"));
        ev.attempted = make_test_request("bad_replace_code");
        ev.reason = static_cast<no::RequestRejectReason>(99);
        std::vector<Event> out;
        drain_one({make_cmd_event(10, ev)}, {}, out);
    }, "unknown RequestRejectReason");

    expect_refusal([] {
        no::MatchRejectedEvent ev{};
        ev.ordinal = 11;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("bad_match_code"));
        ev.reason = static_cast<no::MatchRejectReason>(99);
        std::vector<Event> out;
        drain_one({make_cmd_event(11, ev)}, {}, out);
    }, "unknown MatchRejectReason");

    expect_refusal([] {
        no::CancelledEvent ev{};
        ev.ordinal = 12;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("bad_cancel_code"));
        ev.reason = static_cast<no::CancelReason>(99);
        std::vector<Event> out;
        drain_one({make_cmd_event(12, ev)}, {}, out);
    }, "unknown CancelReason");

    // Accepted order with invalid required numeric term (zero signed_units or NaN price).
    expect_refusal([] {
        no::AcceptedEvent ev{};
        ev.ordinal = 13;
        ev.definition = make_test_def(1, 13, 60000, make_test_request("zero_qty", 0.0));
        std::vector<Event> out;
        drain_one({make_cmd_event(13, ev)}, {}, out);
    }, "zero or nonfinite signed_units");

    expect_refusal([] {
        no::Limit bad_lim{};
        bad_lim.price = std::numeric_limits<double>::quiet_NaN();
        no::AcceptedEvent ev{};
        ev.ordinal = 14;
        ev.definition = make_test_def(1, 14, 60000, make_test_request("nan_lim", 1.0, bad_lim));
        std::vector<Event> out;
        drain_one({make_cmd_event(14, ev)}, {}, out);
    }, "nonfinite Limit::price");

    // Anchored request refusals (F3).
    expect_refusal([] {
        auto req = make_test_request("bad_anchor_owner", 1.0, no::Limit{0.0});
        req.anchor = no::FromOwnerFill{1.0, false, no::NativeAnchorRounding::Raw};
        no::AcceptedEvent ev{};
        ev.ordinal = 15;
        ev.definition = make_test_def(1, 15, 60000, req);
        std::vector<Event> out;
        drain_one({make_cmd_event(15, ev)}, {}, out);
    }, "FromOwnerFill anchor requires WaitForApplied owner");

    expect_refusal([] {
        auto req = make_test_request("bad_anchor_price", 1.0, no::Limit{10.0});
        no::RequestHandle parent{};
        parent.incarnation = 1;
        req.owner = no::WaitForApplied{parent};
        req.anchor = no::FromOwnerFill{1.0, false, no::NativeAnchorRounding::Raw};
        no::AcceptedEvent ev{};
        ev.ordinal = 16;
        ev.definition = make_test_def(2, 16, 60000, req);
        std::vector<Event> out;
        drain_one({make_cmd_event(16, ev)}, {}, out);
    }, "anchored Limit has nonzero price");

    expect_refusal([] {
        auto req = make_test_request("bad_anchor_round", 1.0, no::Limit{0.0});
        no::RequestHandle parent{};
        parent.incarnation = 1;
        req.owner = no::WaitForApplied{parent};
        req.anchor = no::FromOwnerFill{1.0, false, static_cast<no::NativeAnchorRounding>(99)};
        no::AcceptedEvent ev{};
        ev.ordinal = 17;
        ev.definition = make_test_def(2, 17, 60000, req);
        std::vector<Event> out;
        drain_one({make_cmd_event(17, ev)}, {}, out);
    }, "unknown NativeAnchorRounding");

    // NoEffectEvent, QuantityBoundEvent, and ArmedEvent fail-closed refusals (F10, F3).
    expect_refusal([] {
        no::NoEffectEvent ev{};
        ev.ordinal = 18;
        std::vector<Event> out;
        drain_one({make_cmd_event(18, ev)}, {}, out);
    }, "NoEffectEvent missing definition");

    expect_refusal([] {
        no::QuantityBoundEvent ev{};
        ev.ordinal = 19;
        std::vector<Event> out;
        drain_one({make_cmd_event(19, ev)}, {}, out);
    }, "QuantityBoundEvent missing definition");

    expect_refusal([] {
        no::QuantityBoundEvent ev{};
        ev.ordinal = 20;
        ev.definition = make_test_def(2, 1, 60000, make_test_request("qb_bad_rem"));
        ev.source.ordinal = 5;
        ev.source_units = 1.0;
        ev.remaining = no::RemainingProjectionUnbound{};
        std::vector<Event> out;
        drain_one({make_cmd_event(20, ev)}, {}, out);
    }, "QuantityBoundEvent has invalid remaining units");

    expect_refusal([] {
        no::ArmedEvent ev{};
        ev.ordinal = 21;
        std::vector<Event> out;
        drain_one({make_cmd_event(21, ev)}, {}, out);
    }, "ArmedEvent missing definition");

    expect_refusal([] {
        auto req = make_test_request("still_anchored", 1.0, no::Limit{0.0});
        no::RequestHandle parent{};
        parent.incarnation = 1;
        req.owner = no::WaitForApplied{parent};
        req.anchor = no::FromOwnerFill{1.0, false, no::NativeAnchorRounding::Raw};
        no::ArmedEvent ev{};
        ev.ordinal = 22;
        ev.definition = make_test_def(2, 1, 60000, req);
        ev.before = no::Wait{parent};
        no::EnrollmentFromApplied enr{};
        enr.cause.ordinal = 5;
        ev.enrollment = enr;
        std::vector<Event> out;
        drain_one({make_cmd_event(22, ev)}, {}, out);
    }, "ArmedEvent definition still has FromOwnerFill anchor");

    expect_refusal([] {
        no::RequestHandle parent{};
        parent.incarnation = 1;
        no::ArmedEvent ev{};
        ev.ordinal = 23;
        ev.definition = make_test_def(2, 1, 60000, make_test_request("arm_bad_qres", 1.0, no::Limit{101.0}));
        ev.before = no::Wait{parent};
        no::EnrollmentFromApplied enr{};
        enr.cause.ordinal = 5;
        ev.enrollment = enr;
        no::EventId qres{};
        qres.ordinal = 999;
        ev.quantity_resolution = qres;
        std::vector<Event> out;
        drain_one({make_cmd_event(23, ev)}, {}, out);
    }, "unknown quantity_resolution ordinal");

    // F2 fill-pairing mismatches -> named refusals.
    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 24;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("missing_exit"));
        ev.closed_trade_count = 2;
        ev.closed_units = 2.0;
        std::vector<Event> out;
        drain_one({make_cmd_event(24, ev)}, {make_fill("only_one", false, 1.0, 1)}, out);
    }, "fill buffer exhausted");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 25;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("entry_not_exit"));
        ev.closed_trade_count = 1;
        ev.closed_units = 1.0;
        std::vector<Event> out;
        drain_one({make_cmd_event(25, ev)}, {make_fill("wrong_leg", true, 1.0, 1)}, out);
    }, "expected exit fill but got entry fill");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 26;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("inc_mismatch"));
        ev.opened_units = 1.0;
        ev.opened_lot_incarnation = 7;
        std::vector<Event> out;
        drain_one({make_cmd_event(26, ev)}, {make_fill("bad_inc", true, 1.0, 8)}, out);
    }, "entry fill incarnation mismatch");

    expect_refusal([] {
        no::ExecutionAppliedEvent ev{};
        ev.ordinal = 27;
        ev.definition = make_test_def(1, 1, 60000, make_test_request("zero_lot_inc"));
        ev.opened_units = 1.0;
        ev.opened_lot_incarnation = 0;
        std::vector<Event> out;
        drain_one({make_cmd_event(27, ev)}, {make_fill("ent", true, 1.0, 1)}, out);
    }, "zero opened_lot_incarnation");
}

void test_named_reasons_and_non_emitted() {
    // All RequestRejectReason values mapped on both submit and replace stages.
    const std::vector<std::pair<no::RequestRejectReason, const char*>> request_reasons = {
        {no::RequestRejectReason::InvalidQuantity, "invalid_quantity"},
        {no::RequestRejectReason::OffGrid, "off_grid"},
        {no::RequestRejectReason::InvalidTrigger, "invalid_trigger"},
        {no::RequestRejectReason::InvalidCapacity, "invalid_capacity"},
        {no::RequestRejectReason::InvalidOwner, "invalid_owner"},
        {no::RequestRejectReason::InvalidQuantityBasis, "invalid_quantity_basis"},
        {no::RequestRejectReason::InvalidGroup, "invalid_group"},
        {no::RequestRejectReason::PlacementAdmission, "placement_admission"},
    };
    std::uint64_t ord = 100;
    for (const auto& [reason, name] : request_reasons) {
        {
            no::RejectedEvent ev{};
            ev.ordinal = ord;
            ev.request = make_test_request("sub_rej");
            ev.reason = reason;
            std::vector<Event> out;
            drain_one({make_cmd_event(ord++, ev)}, {}, out);
            assert(out.size() == 1);
            const auto rec = parse_json(out[0].payload);
            assert(rec.at("event").text() == "order_reject");
            const auto& o = rec.at("order");
            assert(o.at("reject_stage").text() == "submit");
            assert(o.at("reason").text() == name);
            assert(o.at("reason_code").integer<std::uint64_t>() ==
                   static_cast<std::uint64_t>(reason));
            assert(o.at("incarnation").integer<std::uint64_t>() == 0);
        }
        {
            no::ReplaceRejectedEvent ev{};
            ev.ordinal = ord;
            ev.live_definition = make_test_def(42, 1, 60000, make_test_request("live"));
            ev.attempted = make_test_request("rep_rej");
            ev.reason = reason;
            std::vector<Event> out;
            drain_one({make_cmd_event(ord++, ev)}, {}, out);
            assert(out.size() == 1);
            const auto rec = parse_json(out[0].payload);
            assert(rec.at("event").text() == "order_reject");
            const auto& o = rec.at("order");
            assert(o.at("reject_stage").text() == "replace");
            assert(o.at("reason").text() == name);
            assert(o.at("reason_code").integer<std::uint64_t>() ==
                   static_cast<std::uint64_t>(reason));
            assert(o.at("incarnation").integer<std::uint64_t>() == 42);
        }
    }

    // All MatchRejectReason values mapped on match stage.
    const std::vector<std::pair<no::MatchRejectReason, const char*>> match_reasons = {
        {no::MatchRejectReason::NonpositivePrice, "nonpositive_price"},
        {no::MatchRejectReason::OpeningDirection, "opening_direction"},
        {no::MatchRejectReason::MaxAbsUnits, "max_abs_units"},
        {no::MatchRejectReason::MaxOpenLots, "max_open_lots"},
        {no::MatchRejectReason::InitialMargin, "initial_margin"},
        {no::MatchRejectReason::TermsUnresolved, "terms_unresolved"},
        {no::MatchRejectReason::InvalidTerms, "invalid_terms"},
        {no::MatchRejectReason::NoOppositeExposure, "no_opposite_exposure"},
        {no::MatchRejectReason::HostPrecommit, "host_precommit"},
        {no::MatchRejectReason::RiskLimit, "risk_limit"},
        {no::MatchRejectReason::UnrepresentableQuantity, "unrepresentable_quantity"},
    };
    for (const auto& [reason, name] : match_reasons) {
        no::MatchRejectedEvent ev{};
        ev.ordinal = ord;
        ev.reason = reason;
        ev.definition = make_test_def(55, 1, 60000, make_test_request("match_rej"));
        ev.cursor.point.interval_index = 2;
        ev.cursor.point.effective_time_ms = 120000;
        std::vector<Event> out;
        drain_one({make_cmd_event(ord++, ev)}, {}, out);
        assert(out.size() == 1);
        const auto rec = parse_json(out[0].payload);
        assert(rec.at("event").text() == "order_reject");
        assert(rec.at("bar_index").integer<std::int64_t>() == 2);
        assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
        const auto& o = rec.at("order");
        assert(o.at("reject_stage").text() == "match");
        assert(o.at("reason").text() == name);
        assert(o.at("reason_code").integer<std::uint64_t>() ==
               static_cast<std::uint64_t>(reason));
        assert(o.at("incarnation").integer<std::uint64_t>() == 55);
    }

    // All CancelReason values mapped with explicit names.
    const std::vector<std::pair<no::CancelReason, const char*>> cancel_reasons = {
        {no::CancelReason::User, "user"},
        {no::CancelReason::Group, "group"},
        {no::CancelReason::OwnerGone, "owner_gone"},
        {no::CancelReason::UnsupportedRelation, "unsupported_relation"},
        {no::CancelReason::Superseded, "superseded"},
    };
    for (const auto& [reason, name] : cancel_reasons) {
        no::CancelledEvent ev{};
        ev.ordinal = ord;
        ev.definition = make_test_def(66, 1, 60000, make_test_request("can"));
        ev.reason = reason;
        if (reason != no::CancelReason::User) {
            no::EventId cause{};
            cause.ordinal = ord - 1;
            ev.cause = cause;
        }
        std::vector<Event> out;
        drain_one({make_cmd_event(ord++, ev)}, {}, out);
        assert(out.size() == 1);
        const auto rec = parse_json(out[0].payload);
        assert(rec.at("event").text() == "order_cancel");
        const auto& o = rec.at("order");
        assert(o.at("reason").text() == name);
        assert(o.at("reason_code").integer<std::uint64_t>() ==
               static_cast<std::uint64_t>(reason));
        if (reason == no::CancelReason::User) {
            assert(o.at("cause_ordinal").kind == Json::Kind::Null);
        } else {
            assert(o.at("cause_ordinal").integer<std::uint64_t>() == ord - 2);
        }
    }

    // Kernel direct cancel (CancelReason::User) sets self-cause (cause.ordinal == ordinal).
    {
        const std::uint64_t self_ord = ord++;
        no::CancelledEvent ev{};
        ev.ordinal = self_ord;
        ev.definition = make_test_def(67, 1, 60000, make_test_request("user_self_can"));
        ev.reason = no::CancelReason::User;
        no::EventId self_cause{};
        self_cause.ordinal = self_ord;
        ev.cause = self_cause;
        std::vector<Event> out;
        drain_one({make_cmd_event(self_ord, ev)}, {}, out);
        assert(out.size() == 1);
        const auto rec = parse_json(out[0].payload);
        assert(rec.at("event").text() == "order_cancel");
        const auto& o = rec.at("order");
        assert(o.at("reason").text() == "user");
        assert(o.at("reason_code").integer<std::uint64_t>() == 0);
        assert(o.at("cause_ordinal").integer<std::uint64_t>() == self_ord);
    }

    // NoEffectEvent journals an end record (F10).
    {
        const std::uint64_t ne_ord = ord++;
        no::Request flat_req;
        flat_req.intent = no::Flatten{};
        flat_req.label = "flat_noop_unit";
        flat_req.comment = "flat while flat";
        flat_req.trigger = no::Market{};
        no::NoEffectEvent ev{};
        ev.ordinal = ne_ord;
        ev.definition = make_test_def(68, 1, 60000, flat_req);
        ev.cursor.point.interval_index = 4;
        ev.cursor.point.effective_time_ms = 240000;
        std::vector<Event> out;
        drain_one({make_cmd_event(ne_ord, ev)}, {}, out);
        assert(out.size() == 1);
        const auto rec = parse_json(out[0].payload);
        assert(rec.at("event").text() == "order_no_effect");
        assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ne_ord);
        assert(rec.at("bar_index").integer<std::int64_t>() == 4);
        assert(rec.at("timestamp").integer<std::int64_t>() == 240000);
        const auto& o = rec.at("order");
        assert(o.at("id").text() == "flat_noop_unit");
        assert(o.at("incarnation").integer<std::uint64_t>() == 68);
        assert(o.at("intent").text() == "flatten");
        assert(o.at("reduce_only").value == "true");
    }

    // Anchored create writes JSON null (never 0) and names anchor; QuantityBoundEvent and
    // ArmedEvent journal the bound quantity and materialized levels (F3).
    {
        no::RequestHandle parent{};
        parent.incarnation = 70;

        no::Request tp_req;
        tp_req.intent = no::Reduce{no::OwnerOpenedUnits{}};
        tp_req.label = "anc_tp_unit";
        tp_req.comment = "anchored tp";
        tp_req.trigger = no::Limit{0.0};
        tp_req.owner = no::WaitForApplied{parent};
        tp_req.anchor = no::FromOwnerFill{1.0, false, no::NativeAnchorRounding::Directional};

        no::Request sl_req;
        sl_req.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
        sl_req.label = "anc_sl_unit";
        sl_req.comment = "anchored sl";
        sl_req.trigger = no::Stop{0.0};
        sl_req.owner = no::WaitForApplied{parent};
        sl_req.anchor = no::FromOwnerFill{-0.5, false, no::NativeAnchorRounding::HalfUp};

        no::Request tr_req;
        tr_req.intent = no::Reduce{no::OwnerOpenedUnits{}};
        tr_req.label = "anc_tr_unit";
        tr_req.comment = "anchored trail";
        tr_req.trigger = no::Trail{0.25, 0.0};
        tr_req.owner = no::WaitForApplied{parent};
        tr_req.anchor = no::FromOwnerFill{0.75, false, no::NativeAnchorRounding::Raw};

        const auto tp_def = make_test_def(71, ord, 60000, tp_req);
        no::AcceptedEvent tp_acc{};
        tp_acc.ordinal = ord++;
        tp_acc.definition = tp_def;

        const auto sl_def = make_test_def(72, ord, 60000, sl_req);
        no::AcceptedEvent sl_acc{};
        sl_acc.ordinal = ord++;
        sl_acc.definition = sl_def;

        const auto tr_def = make_test_def(73, ord, 60000, tr_req);
        no::AcceptedEvent tr_acc{};
        tr_acc.ordinal = ord++;
        tr_acc.definition = tr_def;

        const std::uint64_t app_ord = ord++;
        no::ExecutionAppliedEvent parent_app{};
        parent_app.ordinal = app_ord;
        parent_app.definition = make_test_def(70, 1, 60000, make_test_request("parent_unit", 2.5));
        parent_app.opened_units = 2.5;
        parent_app.opened_lot_incarnation = 70;
        parent_app.cursor.point.interval_index = 2;
        parent_app.cursor.point.effective_time_ms = 120000;

        const std::uint64_t qb_ord = ord++;
        no::QuantityBoundEvent qb{};
        qb.ordinal = qb_ord;
        qb.definition = tp_def;
        qb.source.ordinal = app_ord;
        qb.source_units = 2.5;
        qb.pending_total = 0.5;
        qb.effective_deduction = 0.5;
        qb.remaining = no::RemainingProjectionUnits{2.0};

        no::Request tp_armed_req = tp_req;
        tp_armed_req.trigger = no::Limit{101.0};
        tp_armed_req.anchor = no::Absolute{};
        const std::uint64_t tp_arm_ord = ord++;
        no::ArmedEvent tp_arm{};
        tp_arm.ordinal = tp_arm_ord;
        tp_arm.definition = make_test_def(71, tp_acc.ordinal, 60000, tp_armed_req);
        tp_arm.before = no::Wait{parent};
        no::EnrollmentFromApplied tp_enr{};
        tp_enr.cause.ordinal = app_ord;
        tp_enr.cursor = parent_app.cursor;
        tp_arm.enrollment = tp_enr;
        no::EventId qres{};
        qres.ordinal = qb_ord;
        tp_arm.quantity_resolution = qres;

        no::Request sl_armed_req = sl_req;
        sl_armed_req.trigger = no::Stop{99.5};
        sl_armed_req.anchor = no::Absolute{};
        const std::uint64_t sl_arm_ord = ord++;
        no::ArmedEvent sl_arm{};
        sl_arm.ordinal = sl_arm_ord;
        sl_arm.definition = make_test_def(72, sl_acc.ordinal, 60000, sl_armed_req);
        sl_arm.before = no::Wait{parent};
        sl_arm.enrollment = tp_enr;

        std::vector<Event> out;
        drain_one(
            {make_cmd_event(tp_acc.ordinal, tp_acc),
             make_cmd_event(sl_acc.ordinal, sl_acc),
             make_cmd_event(tr_acc.ordinal, tr_acc),
             make_cmd_event(app_ord, parent_app),
             make_cmd_event(qb_ord, qb),
             make_cmd_event(tp_arm_ord, tp_arm),
             make_cmd_event(sl_arm_ord, sl_arm)},
            {make_fill("parent_fill", true, 2.5, 70)},
            out);
        assert(out.size() == 7);

        const auto r_tp = parse_json(out[0].payload);
        assert(r_tp.at("event").text() == "order_create");
        assert(r_tp.at("order").at("limit_price").kind == Json::Kind::Null);
        assert(r_tp.at("order").at("anchor").at("kind").text() == "from_owner_fill");
        assert(r_tp.at("order").at("anchor").at("owner_incarnation").integer<std::uint64_t>() == 70);
        assert(r_tp.at("order").at("anchor").at("offset").real() == 1.0);
        assert(r_tp.at("order").at("anchor").at("rounding").text() == "directional");
        assert(r_tp.at("order").at("anchor").at("ticks").value == "false");

        const auto r_sl = parse_json(out[1].payload);
        assert(r_sl.at("event").text() == "order_create");
        assert(r_sl.at("order").at("stop_price").kind == Json::Kind::Null);
        assert(r_sl.at("order").at("anchor").at("rounding").text() == "half_up");
        assert(r_sl.at("order").at("anchor").at("owner_incarnation").integer<std::uint64_t>() == 70);

        const auto r_tr = parse_json(out[2].payload);
        assert(r_tr.at("event").text() == "order_create");
        assert(r_tr.at("order").at("trail_arm_price").kind == Json::Kind::Null);
        assert(r_tr.at("order").at("trail_offset").real() == 0.25);
        assert(r_tr.at("order").at("anchor").at("rounding").text() == "raw");

        assert(out[3].id == "parent_fill");

        const auto r_qb = parse_json(out[4].payload);
        assert(r_qb.at("event").text() == "order_quantity_bound");
        assert(r_qb.at("bar_index").integer<std::int64_t>() == 2);
        assert(r_qb.at("timestamp").integer<std::int64_t>() == 120000);
        assert(r_qb.at("order").at("quantity").real() == 2.0);
        assert(r_qb.at("order").at("source_units").real() == 2.5);
        assert(r_qb.at("order").at("effective_deduction").real() == 0.5);
        assert(r_qb.at("order").at("source_ordinal").integer<std::uint64_t>() == app_ord);
        assert(r_qb.at("order").at("limit_price").kind == Json::Kind::Null);

        const auto r_tp_arm = parse_json(out[5].payload);
        assert(r_tp_arm.at("event").text() == "order_arm");
        assert(r_tp_arm.at("bar_index").integer<std::int64_t>() == 2);
        assert(r_tp_arm.at("timestamp").integer<std::int64_t>() == 120000);
        assert(r_tp_arm.at("order").at("limit_price").real() == 101.0);
        assert(r_tp_arm.at("order").at("quantity").real() == 2.0);
        assert(r_tp_arm.at("order").at("quantity_resolution_ordinal").integer<std::uint64_t>() == qb_ord);
        assert(r_tp_arm.at("order").at("anchor").kind == Json::Kind::Null);
        assert(r_tp_arm.at("order").at("owner_incarnation").integer<std::uint64_t>() == 70);
        assert(r_tp_arm.at("order").at("cause_ordinal").integer<std::uint64_t>() == app_ord);

        const auto r_sl_arm = parse_json(out[6].payload);
        assert(r_sl_arm.at("event").text() == "order_arm");
        assert(r_sl_arm.at("order").at("stop_price").real() == 99.5);
        assert(r_sl_arm.at("order").at("quantity").kind == Json::Kind::Null);
        assert(r_sl_arm.at("order").at("quantity_resolution_ordinal").kind == Json::Kind::Null);
        assert(r_sl_arm.at("order").at("anchor").kind == Json::Kind::Null);
    }

    // All 9 non-emitted CommandEvent alternatives + Driver + Account are accepted silently.
    pineforge::NativeMarketEvent driver_ev{};
    driver_ev.kind = pineforge::NativeEventKind::Driver;
    driver_ev.ordinal = ord++;
    pineforge::NativeMarketEvent account_ev{};
    account_ev.kind = pineforge::NativeEventKind::Account;
    account_ev.ordinal = ord++;
    std::vector<pineforge::NativeMarketEvent> non_emitted = {
        driver_ev,
        account_ev,
        make_cmd_event(ord++, no::NotWorkingEvent{}),
        make_cmd_event(ord++, no::InvalidHandleEvent{}),
        make_cmd_event(ord++, no::CloseBoundEvent{}),
        make_cmd_event(ord++, no::ActivatedEvent{}),
        make_cmd_event(ord++, no::ReservationReducedEvent{}),
        make_cmd_event(ord++, no::DeferredGroupAdjustmentEvent{}),
        make_cmd_event(ord++, no::TermsResolvedEvent{}),
        make_cmd_event(ord++, no::MarginCallEvent{}),
        make_cmd_event(ord++, no::NativeRiskEvent{}),
    };
    std::vector<Event> out;
    drain_one(non_emitted, {}, out);
    assert(out.empty());
}

void test_fill_order_edge_cases() {
    // Edge case 1: two fills of one order in one cycle (single drain),
    // separated by an intermediate order_create and followed by order_cancel.
    {
        const auto ord7_def = make_test_def(7, 1, 60000, make_test_request("split_order", 2.0));
        const auto ord8_def = make_test_def(8, 11, 60000, make_test_request("mid_order", 1.0));
        no::ExecutionAppliedEvent app1{};
        app1.ordinal = 10;
        app1.definition = ord7_def;
        app1.opened_units = 1.0;
        app1.opened_lot_incarnation = 7;
        app1.terminal = false;
        app1.cursor.point.interval_index = 2;
        app1.cursor.point.effective_time_ms = 120000;

        no::AcceptedEvent mid_acc{};
        mid_acc.ordinal = 11;
        mid_acc.definition = ord8_def;

        no::ExecutionAppliedEvent app2{};
        app2.ordinal = 12;
        app2.definition = ord7_def;
        app2.opened_units = 1.0;
        app2.opened_lot_incarnation = 7;
        app2.terminal = true;
        app2.cursor.point.interval_index = 2;
        app2.cursor.point.effective_time_ms = 120000;

        no::CancelledEvent after_can{};
        after_can.ordinal = 13;
        after_can.definition = ord8_def;
        after_can.reason = no::CancelReason::User;

        std::vector<Event> out;
        drain_one(
            {make_cmd_event(10, app1), make_cmd_event(11, mid_acc),
             make_cmd_event(12, app2), make_cmd_event(13, after_can)},
            {make_fill("split_fill_1", true, 1.0, 7),
             make_fill("split_fill_2", true, 1.0, 7)},
            out);
        assert(out.size() == 4);
        assert(out[0].id == "split_fill_1");
        assert(parse_json(out[1].payload).at("event").text() == "order_create");
        assert(parse_json(out[1].payload).at("kernel_ordinal").integer<std::uint64_t>() == 11);
        assert(out[2].id == "split_fill_2");
        assert(parse_json(out[3].payload).at("event").text() == "order_cancel");
        assert(parse_json(out[3].payload).at("kernel_ordinal").integer<std::uint64_t>() == 13);
    }

    // Edge case 2: exits and an entry on the SAME ExecutionAppliedEvent (reversal).
    {
        const auto rev_def = make_test_def(9, 20, 60000, make_test_request("rev_order", -3.0));
        const auto next_def = make_test_def(10, 22, 120000, make_test_request("after_rev", 1.0));
        no::AcceptedEvent acc_rev{};
        acc_rev.ordinal = 20;
        acc_rev.definition = rev_def;

        no::ExecutionAppliedEvent app_rev{};
        app_rev.ordinal = 21;
        app_rev.definition = rev_def;
        app_rev.closed_trade_count = 2;
        app_rev.closed_units = 2.0;
        app_rev.opened_units = -1.0;
        app_rev.opened_lot_incarnation = 9;
        app_rev.terminal = true;
        app_rev.cursor.point.interval_index = 2;
        app_rev.cursor.point.effective_time_ms = 120000;

        no::AcceptedEvent acc_after{};
        acc_after.ordinal = 22;
        acc_after.definition = next_def;

        std::vector<Event> out;
        drain_one(
            {make_cmd_event(20, acc_rev), make_cmd_event(21, app_rev),
             make_cmd_event(22, acc_after)},
            {make_fill("rev_exit_1", false, 1.0, 1),
             make_fill("rev_exit_2", false, 1.0, 2),
             make_fill("rev_entry_1", true, 1.0, 9)},
            out);
        assert(out.size() == 5);
        assert(parse_json(out[0].payload).at("event").text() == "order_create");
        assert(parse_json(out[0].payload).at("kernel_ordinal").integer<std::uint64_t>() == 20);
        assert(out[1].id == "rev_exit_1");
        assert(out[2].id == "rev_exit_2");
        assert(out[3].id == "rev_entry_1");
        assert(parse_json(out[4].payload).at("event").text() == "order_create");
        assert(parse_json(out[4].payload).at("kernel_ordinal").integer<std::uint64_t>() == 22);
    }

    // Edge case 2b: negative opened_units (short opening) pairs its entry fill on a non-final
    // applied event, and -0.0 opened_units (no lot opened) does not steal a later entry fill.
    {
        const auto short_def = make_test_def(9, 24, 60000, make_test_request("short_ord", -1.0));
        const auto reopen_def = make_test_def(10, 27, 120000, make_test_request("reopen_ord", 1.0));
        no::ExecutionAppliedEvent app_short{};
        app_short.ordinal = 25;
        app_short.definition = short_def;
        app_short.opened_units = -1.0;
        app_short.opened_lot_incarnation = 9;
        app_short.terminal = true;
        app_short.cursor.point.interval_index = 2;
        app_short.cursor.point.effective_time_ms = 120000;

        no::ExecutionAppliedEvent app_close{};
        app_close.ordinal = 26;
        app_close.definition = reopen_def;
        app_close.closed_trade_count = 1;
        app_close.closed_units = 1.0;
        app_close.opened_units = -0.0;
        app_close.opened_lot_incarnation = 0;
        app_close.terminal = true;
        app_close.cursor.point.interval_index = 2;
        app_close.cursor.point.effective_time_ms = 120000;

        no::AcceptedEvent acc_mid{};
        acc_mid.ordinal = 27;
        acc_mid.definition = reopen_def;

        no::ExecutionAppliedEvent app_long{};
        app_long.ordinal = 28;
        app_long.definition = reopen_def;
        app_long.opened_units = 1.0;
        app_long.opened_lot_incarnation = 10;
        app_long.terminal = true;
        app_long.cursor.point.interval_index = 2;
        app_long.cursor.point.effective_time_ms = 120000;

        std::vector<Event> out;
        drain_one(
            {make_cmd_event(25, app_short), make_cmd_event(26, app_close),
             make_cmd_event(27, acc_mid), make_cmd_event(28, app_long)},
            {make_fill("short_entry", true, 1.0, 9),
             make_fill("short_exit", false, 1.0, 9),
             make_fill("long_entry", true, 1.0, 10)},
            out);
        assert(out.size() == 4);
        assert(out[0].id == "short_entry");
        assert(out[1].id == "short_exit");
        assert(parse_json(out[2].payload).at("event").text() == "order_create");
        assert(parse_json(out[2].payload).at("kernel_ordinal").integer<std::uint64_t>() == 27);
        assert(out[3].id == "long_entry");
    }

    // Edge case 3 (F2): two exit ExecutionAppliedEvents in one drain with large non-dyadic lots.
    // (100000.3 + 100000.3) + 100000.3 rounds up by 2^-36; subtracting 100000.3 three times
    // leaves 2^-35 (~2.91e-11 > 1e-12), so float subtraction steals exit_4 before oca_cancel.
    {
        constexpr double kLargeLot = 100000.3;
        const double three_lots = (kLargeLot + kLargeLot) + kLargeLot;
        const auto ex1_def = make_test_def(11, 29, 60000, make_test_request("large_ex1", -three_lots));
        const auto oca_def = make_test_def(12, 30, 60000, make_test_request("large_oca", -kLargeLot));
        const auto ex2_def = make_test_def(13, 31, 60000, make_test_request("large_ex2", -kLargeLot));

        no::ExecutionAppliedEvent app1{};
        app1.ordinal = 50;
        app1.definition = ex1_def;
        app1.closed_trade_count = 3;
        app1.closed_units = three_lots;
        app1.cursor.point.interval_index = 3;
        app1.cursor.point.effective_time_ms = 180000;

        no::CancelledEvent oca_can{};
        oca_can.ordinal = 51;
        oca_can.definition = oca_def;
        oca_can.reason = no::CancelReason::Group;
        no::EventId cause{};
        cause.ordinal = 50;
        oca_can.cause = cause;

        no::ExecutionAppliedEvent app2{};
        app2.ordinal = 52;
        app2.definition = ex2_def;
        app2.closed_trade_count = 1;
        app2.closed_units = kLargeLot;
        app2.cursor.point.interval_index = 3;
        app2.cursor.point.effective_time_ms = 180000;

        std::vector<Event> out;
        drain_one(
            {make_cmd_event(50, app1), make_cmd_event(51, oca_can), make_cmd_event(52, app2)},
            {make_fill("large_exit_1", false, kLargeLot, 1),
             make_fill("large_exit_2", false, kLargeLot, 2),
             make_fill("large_exit_3", false, kLargeLot, 3),
             make_fill("large_exit_4", false, kLargeLot, 4)},
            out);
        assert(out.size() == 5);
        assert(out[0].id == "large_exit_1");
        assert(out[1].id == "large_exit_2");
        assert(out[2].id == "large_exit_3");
        assert(parse_json(out[3].payload).at("event").text() == "order_cancel");
        assert(parse_json(out[3].payload).at("kernel_ordinal").integer<std::uint64_t>() == 51);
        assert(out[4].id == "large_exit_4");
    }

    // Edge case 4 (F2): unpaired leftover fills are refused by name, never flushed silently.
    expect_refusal([] {
        const auto app_def = make_test_def(11, 29, 60000, make_test_request("last_app", 1.0));
        no::ExecutionAppliedEvent app{};
        app.ordinal = 30;
        app.definition = app_def;
        app.opened_units = 1.0;
        app.opened_lot_incarnation = 11;
        app.terminal = true;
        app.cursor.point.interval_index = 3;
        app.cursor.point.effective_time_ms = 180000;
        std::vector<Event> out;
        drain_one(
            {make_cmd_event(30, app)},
            {make_fill("matched_fill", true, 1.0, 11),
             make_fill("leftover_fill", true, 0.5, 999)},
            out);
    }, "unpaired fill actions");

    expect_refusal([] {
        const auto only_def = make_test_def(13, 40, 180000, make_test_request("only_ord", 1.0));
        no::AcceptedEvent only_acc{};
        only_acc.ordinal = 40;
        only_acc.definition = only_def;
        std::vector<Event> out;
        drain_one(
            {make_cmd_event(40, only_acc)},
            {make_fill("orphan_fill", true, 1.0, 888)},
            out);
    }, "unpaired fill actions");
}

struct RunResult {
    int code = -1;
    std::string out;
    std::string err;
};

struct TempDir {
    fs::path path;
    TempDir() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() /
               ("pineforge-order-events-" + std::to_string(::getpid()) + "-" + std::to_string(now));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_text(const fs::path& p, const std::string& content) {
    std::ofstream out(p, std::ios::binary);
    assert(out.good());
    out << content;
    assert(out.good());
}

RunResult run_cmd(const std::vector<std::string>& args) {
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    assert(::pipe(out_pipe) == 0);
    assert(::pipe(err_pipe) == 0);
    const pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& s : args) argv.push_back(const_cast<char*>(s.c_str()));
        argv.push_back(nullptr);
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    RunResult res;
    pollfd fds[2]{{out_pipe[0], POLLIN, 0}, {err_pipe[0], POLLIN, 0}};
    int open_fds = 2;
    char buf[4096];
    while (open_fds > 0) {
        const int rc = ::poll(fds, 2, -1);
        if (rc < 0 && errno == EINTR) continue;
        assert(rc >= 0);
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t n = ::read(fds[i].fd, buf, sizeof buf);
            if (n > 0) {
                (i == 0 ? res.out : res.err).append(buf, static_cast<std::size_t>(n));
            } else if (n == 0 || (n < 0 && errno != EINTR)) {
                ::close(fds[i].fd);
                fds[i].fd = -1;
                --open_fds;
            }
        }
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    res.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return res;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

void assert_order_cancel_record(const Json& rec,
                                std::optional<std::uint64_t> expected_exec_cause = std::nullopt) {
    const auto ord = rec.at("kernel_ordinal").integer<std::uint64_t>();
    const auto& order = rec.at("order");
    assert(order.at("incarnation").integer<std::uint64_t>() > 0);
    const auto id = order.at("id").text();
    if (id == "stp_order" || id == "user_stop") {
        assert(order.at("reason").text() == "user");
        assert(order.at("reason_code").integer<std::uint64_t>() == 0);
        assert(order.at("cause_ordinal").kind == Json::Kind::Number);
        assert(order.at("cause_ordinal").integer<std::uint64_t>() == ord);
    } else if (id == "oca_lose") {
        assert(order.at("reason").text() == "group");
        assert(order.at("reason_code").integer<std::uint64_t>() == 1);
        assert(order.at("cause_ordinal").kind == Json::Kind::Number);
        const auto cause_ord = order.at("cause_ordinal").integer<std::uint64_t>();
        assert(cause_ord > 0 && cause_ord < ord);
        if (expected_exec_cause) {
            assert(cause_ord == *expected_exec_cause);
        }
    } else {
        assert(false && "unexpected order_cancel id");
    }
}

pineforge::NativeRunSpec make_test_native_spec(const std::string& session_key,
                                               double initial_capital,
                                               double max_abs_units) {
    pineforge::NativeRunSpec spec{};
    spec.identity.session_key = session_key;
    spec.identity.run_number = 1;
    spec.input_tf = "1";
    spec.script_tf = "1";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USD";
    spec.basecurrency = "BTC";
    spec.description = "Mock";
    spec.volumetype = "base";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.chart_timezone = "UTC";
    spec.initial_capital = initial_capital;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.slippage_ticks = 0;
    spec.fee_kind = pineforge::NativeFeeKind::Percent;
    spec.fee_value = 0.0;
    spec.close_execution = pineforge::NativeCloseExecution::NextEligiblePoint;
    spec.max_abs_units = max_abs_units;
    spec.allowed_open_directions = pineforge::NativeOpenDirections::Both;
    spec.event_retention = pineforge::NativeEventRetention::Full;
    return spec;
}

std::vector<pineforge::NativeMarketEvent> collect_post_warmup_events(
        pineforge::NativeStrategyHost& host,
        const std::vector<pineforge::Bar>& warmup,
        const std::vector<pineforge::Bar>& live_bars) {
    assert(host.stream_begin(warmup.data(), static_cast<int>(warmup.size()), "1", "1"));
    host.stream_order_actions_clear();
    std::uint64_t cursor = 0;
    const auto ws = host.native_order_event_window_start();
    if (ws > 1) cursor = ws - 1;
    for (const auto& m : host.native_order_events(cursor)) {
        cursor = std::max(cursor, m.ordinal);
    }
    host.native_acknowledge_order_events(cursor);
    std::vector<pineforge::NativeMarketEvent> collected;
    for (const auto& bar : live_bars) {
        assert(host.stream_push_bar(bar));
        const auto batch = host.native_order_events(cursor);
        for (const auto& m : batch) {
            cursor = std::max(cursor, m.ordinal);
            collected.push_back(m);
        }
        host.native_acknowledge_order_events(cursor);
        host.stream_order_actions_clear();
    }
    return collected;
}

void assert_request_terms_match(const Json& o, const no::Request& req) {
    assert(o.at("id").text() == req.label);
    assert(o.at("comment").text() == req.comment);
    if (std::holds_alternative<no::Flatten>(req.intent)) {
        assert(o.at("intent").text() == "flatten");
        assert(o.at("action").kind == Json::Kind::Null);
        assert(o.at("quantity").kind == Json::Kind::Null);
        assert(o.at("reduce_only").value == "true");
    } else if (const auto* red = std::get_if<no::Reduce>(&req.intent)) {
        assert(o.at("intent").text() == "reduce");
        assert(o.at("action").kind == Json::Kind::Null);
        assert(o.at("reduce_only").value == "true");
        if (const auto* eu = std::get_if<no::ExplicitUnits>(&red->size)) {
            assert(o.at("quantity").real() == eu->units);
        } else {
            assert(o.at("quantity").kind == Json::Kind::Null);
        }
    } else if (const auto* tx = std::get_if<no::Transact>(&req.intent)) {
        assert(o.at("intent").text() == "transact");
        assert(o.at("action").text() == (tx->signed_units > 0.0 ? "buy" : "sell"));
        assert(o.at("quantity").real() == std::abs(tx->signed_units));
        assert(o.at("reduce_only").value == "false");
    } else if (const auto* rev = std::get_if<no::ReverseTo>(&req.intent)) {
        assert(o.at("intent").text() == "reverse_to");
        assert(o.at("action").text() == (rev->signed_units > 0.0 ? "buy" : "sell"));
        assert(o.at("quantity").real() == std::abs(rev->signed_units));
        assert(o.at("reduce_only").value == "false");
    } else if (const auto* hs = std::get_if<no::HostSized>(&req.intent)) {
        const bool is_close = hs->kind == no::HostSizedKind::Close;
        assert(o.at("intent").text() == (is_close ? "host_sized_close" : "host_sized_open"));
        assert(o.at("reduce_only").value == (is_close ? "true" : "false"));
        assert(o.at("quantity").kind == Json::Kind::Null);
        if (hs->side) {
            assert(o.at("action").text() == (*hs->side == no::Side::Long ? "buy" : "sell"));
        } else {
            assert(o.at("action").kind == Json::Kind::Null);
        }
    } else if (const auto* sz = std::get_if<no::Sized>(&req.intent)) {
        assert(o.at("intent").text() == "sized");
        assert(o.at("action").text() == (sz->side == no::Side::Long ? "buy" : "sell"));
        assert(o.at("quantity").kind == Json::Kind::Null);
        assert(o.at("reduce_only").value == "false");
    }

    const auto* anc = std::get_if<no::FromOwnerFill>(&req.anchor);
    if (anc) {
        const auto& a = o.at("anchor");
        assert(a.at("kind").text() == "from_owner_fill");
        assert(a.at("offset").real() == anc->offset);
        assert(a.at("owner_incarnation").integer<std::uint64_t>() ==
               std::get<no::WaitForApplied>(req.owner).parent.incarnation);
    } else {
        assert(o.at("anchor").kind == Json::Kind::Null);
    }

    if (std::holds_alternative<no::Market>(req.trigger)) {
        assert(o.at("trigger").text() == "market");
        assert(o.at("limit_price").kind == Json::Kind::Null);
        assert(o.at("stop_price").kind == Json::Kind::Null);
    } else if (const auto* lim = std::get_if<no::Limit>(&req.trigger)) {
        assert(o.at("trigger").text() == "limit");
        if (anc) {
            assert(o.at("limit_price").kind == Json::Kind::Null);
        } else {
            assert(o.at("limit_price").real() == lim->price);
        }
        assert(o.at("stop_price").kind == Json::Kind::Null);
    } else if (const auto* stp = std::get_if<no::Stop>(&req.trigger)) {
        assert(o.at("trigger").text() == "stop");
        if (anc) {
            assert(o.at("stop_price").kind == Json::Kind::Null);
        } else {
            assert(o.at("stop_price").real() == stp->price);
        }
        assert(o.at("limit_price").kind == Json::Kind::Null);
    } else if (const auto* sl = std::get_if<no::StopLimit>(&req.trigger)) {
        assert(o.at("trigger").text() == "stop_limit");
        assert(o.at("stop_price").real() == sl->stop);
        assert(o.at("limit_price").real() == sl->limit);
    } else if (const auto* tr = std::get_if<no::Trail>(&req.trigger)) {
        assert(o.at("trigger").text() == "trail");
        assert(o.at("trail_offset").real() == tr->offset);
        if (anc || !tr->arm_price) {
            assert(o.at("trail_arm_price").kind == Json::Kind::Null);
        } else {
            assert(o.at("trail_arm_price").real() == *tr->arm_price);
        }
    }
}

template <class T, class = void>
struct HasDecisionCoords : std::false_type {};
template <class T>
struct HasDecisionCoords<
    T, std::void_t<decltype(std::declval<const T&>().decision_bar_index),
                   decltype(std::declval<const T&>().decision_time_ms)>>
    : std::true_type {};

void assert_journal_matches_kernel_events(
        const std::vector<pineforge::NativeMarketEvent>& kernel_events,
        const std::vector<Json>& journal_records) {
    std::size_t j = 0;
    std::map<std::uint64_t, double> bound_qty;
    std::map<std::uint64_t, std::pair<std::int64_t, std::int64_t>> applied_coords;
    for (const auto& m : kernel_events) {
        if (m.kind != pineforge::NativeEventKind::Command) continue;
        assert(m.command.has_value());
        if (const auto* ev = std::get_if<no::AcceptedEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_create");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            assert(rec.at("timestamp").integer<std::int64_t>() ==
                   ev->definition->birth.decision_time_lower_bound);
            const auto& o = rec.at("order");
            assert(o.at("incarnation").integer<std::uint64_t>() == ev->definition->handle.incarnation);
            assert_request_terms_match(o, ev->definition->request);
        } else if (const auto* ev = std::get_if<no::RejectedEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_reject");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            if constexpr (HasDecisionCoords<no::RejectedEvent>::value) {
                assert(ev->decision_bar_index >= 0);
                assert(rec.at("bar_index").integer<std::int64_t>() == ev->decision_bar_index);
                assert(rec.at("timestamp").integer<std::int64_t>() == ev->decision_time_ms);
            }
            const auto& o = rec.at("order");
            assert(o.at("reject_stage").text() == "submit");
            assert(o.at("id").text() == ev->request.label);
            assert(o.at("comment").text() == ev->request.comment);
            assert(o.at("reason_code").integer<std::uint64_t>() ==
                   static_cast<std::uint64_t>(ev->reason));
        } else if (const auto* ev = std::get_if<no::ReplacedEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_replace");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            assert(rec.at("timestamp").integer<std::int64_t>() ==
                   ev->successor_definition->birth.decision_time_lower_bound);
            const auto& o = rec.at("order");
            assert(o.at("incarnation").integer<std::uint64_t>() ==
                   ev->successor_definition->handle.incarnation);
            assert(o.at("predecessor_incarnation").integer<std::uint64_t>() ==
                   ev->predecessor_definition->handle.incarnation);
            assert_request_terms_match(o, ev->successor_definition->request);
        } else if (const auto* ev = std::get_if<no::ReplaceRejectedEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_reject");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            if constexpr (HasDecisionCoords<no::ReplaceRejectedEvent>::value) {
                assert(ev->decision_bar_index >= 0);
                assert(rec.at("bar_index").integer<std::int64_t>() == ev->decision_bar_index);
                assert(rec.at("timestamp").integer<std::int64_t>() == ev->decision_time_ms);
            }
            const auto& o = rec.at("order");
            assert(o.at("reject_stage").text() == "replace");
            assert(o.at("incarnation").integer<std::uint64_t>() ==
                   ev->live_definition->handle.incarnation);
            assert(o.at("reason_code").integer<std::uint64_t>() ==
                   static_cast<std::uint64_t>(ev->reason));
        } else if (const auto* ev = std::get_if<no::CancelledEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_cancel");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            if constexpr (HasDecisionCoords<no::CancelledEvent>::value) {
                assert(ev->decision_bar_index >= 0);
                assert(rec.at("bar_index").integer<std::int64_t>() == ev->decision_bar_index);
                assert(rec.at("timestamp").integer<std::int64_t>() == ev->decision_time_ms);
            }
            const auto& o = rec.at("order");
            assert(o.at("incarnation").integer<std::uint64_t>() == ev->definition->handle.incarnation);
            assert(o.at("reason_code").integer<std::uint64_t>() ==
                   static_cast<std::uint64_t>(ev->reason));
            assert_request_terms_match(o, ev->definition->request);
        } else if (const auto* ev = std::get_if<no::MatchRejectedEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_reject");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            assert(rec.at("bar_index").integer<std::int64_t>() == ev->cursor.point.interval_index);
            assert(rec.at("timestamp").integer<std::int64_t>() == ev->cursor.point.effective_time_ms);
            const auto& o = rec.at("order");
            assert(o.at("reject_stage").text() == "match");
            assert(o.at("incarnation").integer<std::uint64_t>() == ev->definition->handle.incarnation);
            assert(o.at("reason_code").integer<std::uint64_t>() ==
                   static_cast<std::uint64_t>(ev->reason));
            assert_request_terms_match(o, ev->definition->request);
        } else if (const auto* ev = std::get_if<no::NoEffectEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_no_effect");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            assert(rec.at("bar_index").integer<std::int64_t>() == ev->cursor.point.interval_index);
            assert(rec.at("timestamp").integer<std::int64_t>() == ev->cursor.point.effective_time_ms);
            const auto& o = rec.at("order");
            assert(o.at("incarnation").integer<std::uint64_t>() == ev->definition->handle.incarnation);
            assert_request_terms_match(o, ev->definition->request);
        } else if (const auto* ev = std::get_if<no::QuantityBoundEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_quantity_bound");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            const auto& src_coords = applied_coords.at(ev->source.ordinal);
            assert(rec.at("bar_index").integer<std::int64_t>() == src_coords.first);
            assert(rec.at("timestamp").integer<std::int64_t>() == src_coords.second);
            const double q = std::get<no::RemainingProjectionUnits>(ev->remaining).q;
            bound_qty[ev->ordinal] = q;
            const auto& o = rec.at("order");
            assert(o.at("incarnation").integer<std::uint64_t>() == ev->definition->handle.incarnation);
            assert(o.at("quantity").real() == q);
            assert(o.at("source_ordinal").integer<std::uint64_t>() == ev->source.ordinal);
            assert(o.at("source_units").real() == ev->source_units);
        } else if (const auto* ev = std::get_if<no::ArmedEvent>(&*m.command)) {
            assert(j < journal_records.size());
            const auto& rec = journal_records[j++];
            assert(rec.at("event").text() == "order_arm");
            assert(rec.at("kernel_ordinal").integer<std::uint64_t>() == ev->ordinal);
            if (const auto* enr = std::get_if<no::EnrollmentFromApplied>(&ev->enrollment)) {
                assert(rec.at("bar_index").integer<std::int64_t>() == enr->cursor.point.interval_index);
                assert(rec.at("timestamp").integer<std::int64_t>() == enr->cursor.point.effective_time_ms);
            }
            const auto& o = rec.at("order");
            assert(o.at("incarnation").integer<std::uint64_t>() == ev->definition->handle.incarnation);
            assert(o.at("anchor").kind == Json::Kind::Null);
            assert(o.at("owner_incarnation").integer<std::uint64_t>() ==
                   std::get<no::Wait>(ev->before).parent.incarnation);
            if (const auto* lim = std::get_if<no::Limit>(&ev->definition->request.trigger)) {
                assert(o.at("limit_price").real() == lim->price);
            } else if (const auto* stp = std::get_if<no::Stop>(&ev->definition->request.trigger)) {
                assert(o.at("stop_price").real() == stp->price);
            } else if (const auto* tr = std::get_if<no::Trail>(&ev->definition->request.trigger)) {
                assert(tr->arm_price.has_value());
                assert(o.at("trail_arm_price").real() == *tr->arm_price);
            }
            if (ev->quantity_resolution) {
                assert(o.at("quantity").real() == bound_qty.at(ev->quantity_resolution->ordinal));
            }
        } else if (const auto* ev = std::get_if<no::ExecutionAppliedEvent>(&*m.command)) {
            applied_coords[ev->ordinal] = {
                ev->cursor.point.interval_index, ev->cursor.point.effective_time_ms};
            for (std::size_t k = 0; k < ev->closed_trade_count; ++k) {
                assert(j < journal_records.size());
                const auto& rec = journal_records[j++];
                assert(rec.at("event").text() == "order_action");
                assert(rec.at("bar_index").integer<std::int64_t>() == ev->cursor.point.interval_index);
                assert(rec.at("timestamp").integer<std::int64_t>() == ev->cursor.point.effective_time_ms);
                assert(rec.at("order").at("leg").text() == "exit");
            }
            if (ev->opened_units != 0.0) {
                assert(j < journal_records.size());
                const auto& rec = journal_records[j++];
                assert(rec.at("event").text() == "order_action");
                assert(rec.at("bar_index").integer<std::int64_t>() == ev->cursor.point.interval_index);
                assert(rec.at("timestamp").integer<std::int64_t>() == ev->cursor.point.effective_time_ms);
                assert(rec.at("order").at("leg").text() == "entry");
                assert(rec.at("order").at("entry_incarnation").integer<std::uint64_t>() ==
                       ev->opened_lot_incarnation);
            }
        }
    }
    assert(j == journal_records.size());
}

void test_caused_cancel_single_run(const std::string& runner, const std::string& plugin,
                                   const fs::path& tmp_path) {
    const fs::path cfg = tmp_path / "caused_config.json";
    write_text(cfg,
        "{\"run\":{\"session_key\":\"order-events-caused-cancel\",\"run_number\":1},"
        "\"clock\":{\"input_tf\":\"1\",\"script_tf\":\"1\",\"timezone\":\"UTC\","
        "\"session\":\"24x7\",\"chart_timezone\":\"UTC\"},"
        "\"instrument\":{\"ticker\":\"MOCK\",\"tickerid\":\"TEST:MOCK\",\"type\":\"crypto\","
        "\"currency\":\"USD\",\"basecurrency\":\"BTC\",\"description\":\"Mock\",\"volumetype\":\"base\"},"
        "\"execution\":{\"initial_capital\":100000,\"point_value\":1,\"account_fx\":1,"
        "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"Percent\",\"fee_value\":0,"
        "\"quantity_grid\":null,\"close_execution\":\"NextEligiblePoint\",\"max_abs_units\":5,"
        "\"max_open_lots\":null,\"allowed_open_directions\":3,\"initial_margin_fraction\":null}}\n");

    const fs::path warmup = tmp_path / "caused_warmup.csv";
    write_text(warmup, "timestamp,open,high,low,close,volume\n0,200,201,199,200,10\n");

    const fs::path feed = tmp_path / "caused_feed.jsonl";
    write_text(feed,
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":200,\"h\":201,\"l\":199,\"c\":200,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":200,\"h\":201,\"l\":199,\"c\":200,\"v\":10}}\n");

    const auto run_once = [&](const fs::path& ledger, const std::vector<std::string>& extra = {}) {
        std::vector<std::string> a = {
            runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
            "--warmup", warmup.string(), "--mode", "bars", "--feed", feed.string(),
            "--ledger", ledger.string(), "--order-events"};
        for (const auto& e : extra) a.push_back(e);
        return run_cmd(a);
    };

    // Split run (bar 1 then resume to bar 2) vs one-shot replay (F6).
    const fs::path split_ledger = tmp_path / "caused_split.sqlite3";
    const auto s1 = run_once(split_ledger, {"--max-events", "1"});
    assert(s1.code == 0 && parse_json(s1.out).at("inputs_committed").integer<std::uint64_t>() == 1);
    const auto s2 = run_once(split_ledger);
    assert(s2.code == 0 && parse_json(s2.out).at("inputs_committed").integer<std::uint64_t>() == 2);

    const fs::path replay_ledger = tmp_path / "caused_replay.sqlite3";
    const auto r1 = run_once(replay_ledger);
    assert(r1.code == 0 && parse_json(r1.out).at("inputs_committed").integer<std::uint64_t>() == 2);

    const auto single_actions = run_cmd({runner, "actions", "--ledger", split_ledger.string(), "--after", "0"});
    const auto replay_actions = run_cmd({runner, "actions", "--ledger", replay_ledger.string(), "--after", "0"});
    assert(single_actions.code == 0 && replay_actions.code == 0);

    const auto lines = split_lines(single_actions.out);
    const auto replay_lines = split_lines(replay_actions.out);
    assert(!lines.empty() && lines == replay_lines);

    std::vector<Json> recs;
    recs.reserve(lines.size());
    std::uint64_t expected_exec_ord = 0;
    for (const auto& line : lines) {
        const auto rec = parse_json(line);
        if (rec.at("event").text() == "order_create" &&
            rec.at("order").at("id").text() == "after_oca") {
            expected_exec_ord = static_cast<std::uint64_t>(
                std::stoull(rec.at("order").at("comment").text()));
        }
        recs.push_back(rec);
    }
    assert(expected_exec_ord > 0);

    std::size_t creates = 0, cancels = 0, fills = 0;
    bool saw_oca_cancel = false, saw_user_cancel = false;
    std::uint64_t prev_ordinal = 0;
    for (const auto& rec : recs) {
        const auto kind = rec.at("event").text();
        if (kind == "order_action") {
            assert(rec.at("schema_version").text() == "pineforge-native-order-action/v1");
            assert(rec.at("order").at("id").text() == "oca_win");
            ++fills;
            continue;
        }
        assert(rec.at("schema_version").text() == "pineforge-native-order-event/v1");
        const auto ord = rec.at("kernel_ordinal").integer<std::uint64_t>();
        assert(ord > prev_ordinal);
        prev_ordinal = ord;
        assert(rec.at("bar_index").integer<std::int64_t>() >= 1);
        assert(rec.at("timestamp").integer<std::int64_t>() > 0);
        const auto& order = rec.at("order");
        if (kind == "order_create") {
            ++creates;
        } else if (kind == "order_cancel") {
            assert_order_cancel_record(rec, expected_exec_ord);
            const auto id = order.at("id").text();
            if (id == "oca_lose") {
                assert(rec.at("bar_index").integer<std::int64_t>() == 2);
                assert(order.at("trigger").text() == "limit");
                assert(order.at("limit_price").real() == 190.0);
                saw_oca_cancel = true;
            } else if (id == "user_stop") {
                assert(order.at("trigger").text() == "stop");
                assert(order.at("stop_price").real() == 180.0);
                saw_user_cancel = true;
            }
            ++cancels;
        } else {
            assert(false && "unexpected event kind in caused-cancel run");
        }
    }
    assert(creates == 4 && cancels == 2 && fills == 1);
    assert(saw_oca_cancel && saw_user_cancel);
}

void test_anchored_and_lifecycle_e2e(const std::string& runner, const std::string& plugin,
                                     const fs::path& tmp_path) {
    const fs::path cfg = tmp_path / "anchored_config.json";
    write_text(cfg,
        "{\"run\":{\"session_key\":\"order-events-anchored\",\"run_number\":1},"
        "\"clock\":{\"input_tf\":\"1\",\"script_tf\":\"1\",\"timezone\":\"UTC\","
        "\"session\":\"24x7\",\"chart_timezone\":\"UTC\"},"
        "\"instrument\":{\"ticker\":\"MOCK\",\"tickerid\":\"TEST:MOCK\",\"type\":\"crypto\","
        "\"currency\":\"USD\",\"basecurrency\":\"BTC\",\"description\":\"Mock\",\"volumetype\":\"base\"},"
        "\"execution\":{\"initial_capital\":100000,\"point_value\":1,\"account_fx\":1,"
        "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"Percent\",\"fee_value\":0,"
        "\"quantity_grid\":null,\"close_execution\":\"NextEligiblePoint\",\"max_abs_units\":20,"
        "\"max_open_lots\":null,\"allowed_open_directions\":3,\"initial_margin_fraction\":null}}\n");

    const fs::path warmup = tmp_path / "anchored_warmup.csv";
    write_text(warmup, "timestamp,open,high,low,close,volume\n0,300,301,299,300,10\n");

    const fs::path feed = tmp_path / "anchored_feed.jsonl";
    write_text(feed,
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":300,\"h\":301,\"l\":299,\"c\":300,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":300,\"h\":300.4,\"l\":299.7,\"c\":300.1,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":180000,\"o\":300.2,\"h\":301.5,\"l\":300.0,\"c\":301.2,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":240000,\"o\":301.2,\"h\":302.0,\"l\":300.0,\"c\":301.0,\"v\":10}}\n");

    // Also test a batch-record feed carrying the exact same 4 bars (F4).
    const fs::path batch_feed = tmp_path / "anchored_batch_feed.jsonl";
    write_text(batch_feed,
        "[{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":300,\"h\":301,\"l\":299,\"c\":300,\"v\":10}},"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":300,\"h\":300.4,\"l\":299.7,\"c\":300.1,\"v\":10}}]\n"
        "[{\"type\":\"bar\",\"bar\":{\"ts_open\":180000,\"o\":300.2,\"h\":301.5,\"l\":300.0,\"c\":301.2,\"v\":10}},"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":240000,\"o\":301.2,\"h\":302.0,\"l\":300.0,\"c\":301.0,\"v\":10}}]\n");

    const fs::path ledger = tmp_path / "anchored.sqlite3";
    const auto res = run_cmd({
        runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
        "--warmup", warmup.string(), "--mode", "bars", "--feed", feed.string(),
        "--ledger", ledger.string(), "--order-events"});
    assert(res.code == 0 && parse_json(res.out).at("inputs_committed").integer<std::uint64_t>() == 4);

    const fs::path batch_ledger = tmp_path / "anchored_batch.sqlite3";
    const auto bres = run_cmd({
        runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
        "--warmup", warmup.string(), "--mode", "bars", "--feed", batch_feed.string(),
        "--ledger", batch_ledger.string(), "--order-events"});
    assert(bres.code == 0 && parse_json(bres.out).at("inputs_committed").integer<std::uint64_t>() == 2);

    const auto act = run_cmd({runner, "actions", "--ledger", ledger.string(), "--after", "0"});
    const auto bact = run_cmd({runner, "actions", "--ledger", batch_ledger.string(), "--after", "0"});
    assert(act.code == 0 && bact.code == 0);
    const auto lines = split_lines(act.out);
    const auto blines = split_lines(bact.out);
    assert(!lines.empty() && lines == blines);

    std::vector<Json> recs;
    recs.reserve(lines.size());
    for (const auto& l : lines) recs.push_back(parse_json(l));

    // Compare journal record-by-record against the kernel's own native_events() (F5).
    OrderEventsStrategy host;
    const auto setup = host.configure_native(make_test_native_spec("order-events-anchored", 100000.0, 20.0));
    assert(setup.status == pineforge::NativeSetupStatus::Applied);
    const std::vector<pineforge::Bar> wbars = {{300.0, 301.0, 299.0, 300.0, 10.0, 0}};
    const std::vector<pineforge::Bar> lbars = {
        {300.0, 301.0, 299.0, 300.0, 10.0, 60000},
        {300.0, 300.4, 299.7, 300.1, 10.0, 120000},
        {300.2, 301.5, 300.0, 301.2, 10.0, 180000},
        {301.2, 302.0, 300.0, 301.0, 10.0, 240000},
    };
    const auto kernel_events = collect_post_warmup_events(host, wbars, lbars);
    assert_journal_matches_kernel_events(kernel_events, recs);

    // Explicitly pin F3 (anchored null create + armed materialized levels + bound quantity)
    // and F10 (NoEffectEvent end record).
    bool saw_tp_create = false, saw_sl_create = false;
    bool saw_tp_qb = false, saw_sl_qb = false;
    bool saw_tp_arm = false, saw_sl_arm = false;
    bool saw_no_effect = false;
    std::uint64_t parent_inc = 0;
    for (const auto& rec : recs) {
        const auto ev = rec.at("event").text();
        if (ev == "order_action") continue;
        const auto& o = rec.at("order");
        const auto id = o.at("id").text();
        if (ev == "order_create") {
            if (id == "anc_entry") parent_inc = o.at("incarnation").integer<std::uint64_t>();
            if (id == "anc_tp") {
                assert(o.at("limit_price").kind == Json::Kind::Null);
                assert(o.at("anchor").at("kind").text() == "from_owner_fill");
                assert(o.at("anchor").at("owner_incarnation").integer<std::uint64_t>() == parent_inc);
                saw_tp_create = true;
            }
            if (id == "anc_sl") {
                assert(o.at("stop_price").kind == Json::Kind::Null);
                assert(o.at("anchor").at("kind").text() == "from_owner_fill");
                assert(o.at("anchor").at("owner_incarnation").integer<std::uint64_t>() == parent_inc);
                saw_sl_create = true;
            }
        } else if (ev == "order_quantity_bound") {
            if (id == "anc_tp") {
                assert(o.at("quantity").real() == 2.0);
                saw_tp_qb = true;
            }
            if (id == "anc_sl") {
                assert(o.at("quantity").real() == 2.0);
                saw_sl_qb = true;
            }
        } else if (ev == "order_arm") {
            if (id == "anc_tp") {
                assert(o.at("limit_price").real() == 301.0);
                assert(o.at("quantity").real() == 2.0);
                assert(o.at("anchor").kind == Json::Kind::Null);
                saw_tp_arm = true;
            }
            if (id == "anc_sl") {
                assert(o.at("stop_price").real() == 299.5);
                assert(o.at("quantity").real() == 2.0);
                assert(o.at("anchor").kind == Json::Kind::Null);
                saw_sl_arm = true;
            }
        } else if (ev == "order_no_effect") {
            assert(id == "flat_noop");
            saw_no_effect = true;
        }
    }
    assert(parent_inc > 0);
    assert(saw_tp_create && saw_sl_create);
    assert(saw_tp_qb && saw_sl_qb);
    assert(saw_tp_arm && saw_sl_arm);
    assert(saw_no_effect);
}

void test_large_nondyadic_exit_order_e2e(const std::string& runner, const std::string& plugin,
                                         const fs::path& tmp_path) {
    const fs::path cfg = tmp_path / "large_config.json";
    write_text(cfg,
        "{\"run\":{\"session_key\":\"order-events-large-exit\",\"run_number\":1},"
        "\"clock\":{\"input_tf\":\"1\",\"script_tf\":\"1\",\"timezone\":\"UTC\","
        "\"session\":\"24x7\",\"chart_timezone\":\"UTC\"},"
        "\"instrument\":{\"ticker\":\"MOCK\",\"tickerid\":\"TEST:MOCK\",\"type\":\"crypto\","
        "\"currency\":\"USD\",\"basecurrency\":\"BTC\",\"description\":\"Mock\",\"volumetype\":\"base\"},"
        "\"execution\":{\"initial_capital\":1000000000,\"point_value\":1,\"account_fx\":1,"
        "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"Percent\",\"fee_value\":0,"
        "\"quantity_grid\":null,\"close_execution\":\"NextEligiblePoint\",\"max_abs_units\":1000000,"
        "\"max_open_lots\":null,\"allowed_open_directions\":3,\"initial_margin_fraction\":null}}\n");

    const fs::path warmup = tmp_path / "large_warmup.csv";
    write_text(warmup, "timestamp,open,high,low,close,volume\n0,400,401,399,400,10\n");

    const fs::path feed = tmp_path / "large_feed.jsonl";
    write_text(feed,
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":400,\"h\":401,\"l\":399,\"c\":400,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":400,\"h\":401,\"l\":399,\"c\":400,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":180000,\"o\":400,\"h\":401,\"l\":399,\"c\":400,\"v\":10}}\n");

    const fs::path ledger = tmp_path / "large.sqlite3";
    const auto res = run_cmd({
        runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
        "--warmup", warmup.string(), "--mode", "bars", "--feed", feed.string(),
        "--ledger", ledger.string(), "--order-events"});
    assert(res.code == 0 && parse_json(res.out).at("inputs_committed").integer<std::uint64_t>() == 3);

    const auto act = run_cmd({runner, "actions", "--ledger", ledger.string(), "--after", "0"});
    assert(act.code == 0);
    const auto lines = split_lines(act.out);
    assert(!lines.empty());
    std::vector<Json> recs;
    recs.reserve(lines.size());
    for (const auto& l : lines) recs.push_back(parse_json(l));

    OrderEventsStrategy host;
    const auto setup = host.configure_native(
        make_test_native_spec("order-events-large-exit", 1000000000.0, 1000000.0));
    assert(setup.status == pineforge::NativeSetupStatus::Applied);
    const std::vector<pineforge::Bar> wbars = {{400.0, 401.0, 399.0, 400.0, 10.0, 0}};
    const std::vector<pineforge::Bar> lbars = {
        {400.0, 401.0, 399.0, 400.0, 10.0, 60000},
        {400.0, 401.0, 399.0, 400.0, 10.0, 120000},
        {400.0, 401.0, 399.0, 400.0, 10.0, 180000},
    };
    const auto kernel_events = collect_post_warmup_events(host, wbars, lbars);
    assert_journal_matches_kernel_events(kernel_events, recs);

    // Bar 3 tail must be: 3 exit fills from large_exit_1, then order_cancel(large_oca_sib),
    // then 1 exit fill from large_exit_2.
    assert(recs.size() >= 5);
    const std::size_t base = recs.size() - 5;
    for (std::size_t i = 0; i < 3; ++i) {
        assert(recs[base + i].at("event").text() == "order_action");
        assert(recs[base + i].at("order").at("leg").text() == "exit");
    }
    assert(recs[base + 3].at("event").text() == "order_cancel");
    assert(recs[base + 3].at("order").at("id").text() == "large_oca_sib");
    assert(recs[base + 3].at("order").at("reason").text() == "group");
    assert(recs[base + 4].at("event").text() == "order_action");
    assert(recs[base + 4].at("order").at("leg").text() == "exit");
}

void test_fill_point_rejects_and_cancel_e2e(const std::string& runner, const std::string& plugin,
                                            const fs::path& tmp_path) {
    const fs::path cfg = tmp_path / "fill_point_config.json";
    write_text(cfg,
        "{\"run\":{\"session_key\":\"order-events-fill-point\",\"run_number\":1},"
        "\"clock\":{\"input_tf\":\"1\",\"script_tf\":\"1\",\"timezone\":\"UTC\","
        "\"session\":\"24x7\",\"chart_timezone\":\"UTC\"},"
        "\"instrument\":{\"ticker\":\"MOCK\",\"tickerid\":\"TEST:MOCK\",\"type\":\"crypto\","
        "\"currency\":\"USD\",\"basecurrency\":\"BTC\",\"description\":\"Mock\",\"volumetype\":\"base\"},"
        "\"execution\":{\"initial_capital\":100000,\"point_value\":1,\"account_fx\":1,"
        "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"Percent\",\"fee_value\":0,"
        "\"quantity_grid\":null,\"close_execution\":\"NextEligiblePoint\",\"max_abs_units\":20,"
        "\"max_open_lots\":null,\"allowed_open_directions\":3,\"initial_margin_fraction\":null}}\n");

    const fs::path warmup = tmp_path / "fill_point_warmup.csv";
    write_text(warmup, "timestamp,open,high,low,close,volume\n0,500,501,499,500,10\n");

    const fs::path feed = tmp_path / "fill_point_feed.jsonl";
    write_text(feed,
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":500,\"h\":501,\"l\":499,\"c\":500,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":500,\"h\":501,\"l\":499,\"c\":500,\"v\":10}}\n");

    const auto run_once = [&](const fs::path& ledger, const std::vector<std::string>& extra = {}) {
        std::vector<std::string> a = {
            runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
            "--warmup", warmup.string(), "--mode", "bars", "--feed", feed.string(),
            "--ledger", ledger.string(), "--order-events"};
        for (const auto& e : extra) a.push_back(e);
        return run_cmd(a);
    };

    const fs::path ledger = tmp_path / "fill_point.sqlite3";
    const auto r1 = run_once(ledger);
    assert(r1.code == 0 && parse_json(r1.out).at("inputs_committed").integer<std::uint64_t>() == 2);

    const fs::path split_ledger = tmp_path / "fill_point_split.sqlite3";
    const auto s1 = run_once(split_ledger, {"--max-events", "1"});
    assert(s1.code == 0 && parse_json(s1.out).at("inputs_committed").integer<std::uint64_t>() == 1);
    const auto s2 = run_once(split_ledger);
    assert(s2.code == 0 && parse_json(s2.out).at("inputs_committed").integer<std::uint64_t>() == 2);

    const auto act = run_cmd({runner, "actions", "--ledger", ledger.string(), "--after", "0"});
    const auto sact = run_cmd({runner, "actions", "--ledger", split_ledger.string(), "--after", "0"});
    assert(act.code == 0 && sact.code == 0);
    const auto lines = split_lines(act.out);
    assert(!lines.empty() && lines == split_lines(sact.out));

    std::vector<Json> recs;
    recs.reserve(lines.size());
    for (const auto& l : lines) recs.push_back(parse_json(l));

    OrderEventsStrategy host;
    const auto setup = host.configure_native(
        make_test_native_spec("order-events-fill-point", 100000.0, 20.0));
    assert(setup.status == pineforge::NativeSetupStatus::Applied);
    const std::vector<pineforge::Bar> wbars = {{500.0, 501.0, 499.0, 500.0, 10.0, 0}};
    const std::vector<pineforge::Bar> lbars = {
        {500.0, 501.0, 499.0, 500.0, 10.0, 60000},
        {500.0, 501.0, 499.0, 500.0, 10.0, 120000},
    };
    const auto kernel_events = collect_post_warmup_events(host, wbars, lbars);
    assert_journal_matches_kernel_events(kernel_events, recs);

    // At bar 2 open (bar_index=2, effective_time_ms=120000), fill_trigger fills and
    // on_native_applied triggers a submit reject, a replace reject and a user cancel.
    // By drain time after bar 2 close, decision_floor has advanced to 180000.
    bool saw_submit_rej = false, saw_replace_rej = false;
    bool saw_user_cancel = false, saw_group_cancel = false;
    for (const auto& rec : recs) {
        const auto kind = rec.at("event").text();
        if (kind == "order_action") continue;
        const auto& o = rec.at("order");
        const auto id = o.at("id").text();
        if (kind == "order_reject" && o.at("reject_stage").text() == "submit" &&
            id == "fill_bad_submit") {
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_submit_rej = true;
        } else if (kind == "order_reject" && o.at("reject_stage").text() == "replace" &&
                   id == "fill_bad_replace") {
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_replace_rej = true;
        } else if (kind == "order_cancel" && id == "fill_rep_target") {
            assert(o.at("reason").text() == "user");
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_user_cancel = true;
        } else if (kind == "order_cancel" && id == "fill_oca_sib") {
            assert(o.at("reason").text() == "group");
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_group_cancel = true;
        }
    }
    assert(saw_submit_rej && saw_replace_rej && saw_user_cancel && saw_group_cancel);
}

void test_cross_drain_decision_coords() {
    OrderEventsStrategy host;
    const auto setup = host.configure_native(
        make_test_native_spec("order-events-cross-drain", 100000.0, 20.0));
    assert(setup.status == pineforge::NativeSetupStatus::Applied);

    const std::vector<pineforge::Bar> warmup = {{500.0, 501.0, 499.0, 500.0, 10.0, 0}};
    assert(host.stream_begin(warmup.data(), static_cast<int>(warmup.size()), "1", "1"));
    host.stream_order_actions_clear();

    OrderEventTracker tracker;
    tracker.sync_after_warmup(host);

    // Bar 1 places fill_trigger, fill_oca_sib and fill_rep_target.
    assert(host.stream_push_bar({500.0, 501.0, 499.0, 500.0, 10.0, 60000}));
    std::vector<Event> bar1_out;
    tracker.drain(host, {}, 1, "dep", "strat", "TEST:MOCK", "1", bar1_out);
    host.stream_order_actions_clear();
    assert(bar1_out.size() == 3);

    std::uint64_t bar1_cursor = 0;
    for (const auto& m : host.native_events(0)) {
        bar1_cursor = std::max(bar1_cursor, m.ordinal);
    }

    // Bar 2 fills fill_trigger at bar 2 open (bar_index=2, ts=120000), group-cancels
    // fill_oca_sib, and in on_native_applied produces fill_bad_submit, fill_bad_replace
    // and user cancel of fill_rep_target.
    assert(host.stream_push_bar({500.0, 501.0, 499.0, 500.0, 10.0, 120000}));
    const auto bar2_events = host.native_events(bar1_cursor);
    host.stream_order_actions_clear();

    std::size_t applied_pos = bar2_events.size();
    std::uint64_t fill_inc = 0;
    for (std::size_t i = 0; i < bar2_events.size(); ++i) {
        if (bar2_events[i].kind != pineforge::NativeEventKind::Command || !bar2_events[i].command) {
            continue;
        }
        if (const auto* app = std::get_if<no::ExecutionAppliedEvent>(&*bar2_events[i].command)) {
            applied_pos = i;
            fill_inc = app->opened_lot_incarnation;
            break;
        }
    }
    assert(applied_pos < bar2_events.size() && fill_inc > 0);

    // Drain 1 stops right after ExecutionAppliedEvent; Drain 2 runs after bar 3 advances
    // decision_floor to 240000 and fallback_bar_index to 3.
    const std::vector<pineforge::NativeMarketEvent> drain1_events(
        bar2_events.begin(), bar2_events.begin() + static_cast<std::ptrdiff_t>(applied_pos + 1));
    const std::vector<pineforge::NativeMarketEvent> drain2_events(
        bar2_events.begin() + static_cast<std::ptrdiff_t>(applied_pos + 1), bar2_events.end());
    assert(!drain2_events.empty());

    std::vector<Event> drain1_out;
    tracker.drain_events(drain1_events, host.native_decision_floor(),
                         {make_fill("bar2_open_fill", true, 1.0, fill_inc)}, 2,
                         "dep", "strat", "TEST:MOCK", "1", drain1_out);
    assert(drain1_out.size() == 1);

    assert(host.stream_push_bar({500.0, 501.0, 499.0, 500.0, 10.0, 180000}));
    const std::int64_t bar3_floor = host.native_decision_floor();
    assert(bar3_floor == 240000);

    std::vector<Event> drain2_out;
    tracker.drain_events(drain2_events, bar3_floor, {}, 3,
                         "dep", "strat", "TEST:MOCK", "1", drain2_out);

    bool saw_group_cancel = false, saw_user_cancel = false;
    bool saw_submit_rej = false, saw_replace_rej = false;
    for (const auto& ev : drain2_out) {
        const auto rec = parse_json(ev.payload);
        const auto kind = rec.at("event").text();
        const auto& o = rec.at("order");
        const auto id = o.at("id").text();
        if (kind == "order_cancel" && id == "fill_oca_sib") {
            assert(o.at("reason").text() == "group");
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_group_cancel = true;
        } else if (kind == "order_cancel" && id == "fill_rep_target") {
            assert(o.at("reason").text() == "user");
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_user_cancel = true;
        } else if (kind == "order_reject" && o.at("reject_stage").text() == "submit" &&
                   id == "fill_bad_submit") {
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_submit_rej = true;
        } else if (kind == "order_reject" && o.at("reject_stage").text() == "replace" &&
                   id == "fill_bad_replace") {
            assert(rec.at("bar_index").integer<std::int64_t>() == 2);
            assert(rec.at("timestamp").integer<std::int64_t>() == 120000);
            saw_replace_rej = true;
        }
    }
    assert(saw_group_cancel && saw_user_cancel && saw_submit_rej && saw_replace_rej);
}

#ifdef PF_TEST_HAS_SOURCE_LAYER
class PineAnchoredReferenceStrategy final : public pineforge::source::PineStrategyHost {
public:
    PineAnchoredReferenceStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar&) override {
        const double kNaN = std::numeric_limits<double>::quiet_NaN();
        if (bar_index_ == 1) {
            strategy_entry("L", true, kNaN, kNaN, kNaN, "pine_entry");
            strategy_exit("X", "L", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0,
                          "tp_sl", kNaN, {}, 100.0, 50.0);
        }
    }
};

void require_pine_cmd_ok(const char* label, const RunResult& r,
                         std::optional<std::uint64_t> expected_committed = std::nullopt) {
    bool ok = (r.code == 0);
    std::optional<std::uint64_t> actual_committed;
    std::string parse_err;
    if (ok && expected_committed) {
        try {
            actual_committed = parse_json(r.out).at("inputs_committed").integer<std::uint64_t>();
            ok = (*actual_committed == *expected_committed);
        } catch (const std::exception& e) {
            ok = false;
            parse_err = e.what();
        }
    }
    if (!ok) {
        std::cerr << "test_pine_anchored_e2e failed [" << label << "]: exit_code=" << r.code;
        if (expected_committed) {
            std::cerr << " expected_inputs_committed=" << *expected_committed;
            if (actual_committed) {
                std::cerr << " actual_inputs_committed=" << *actual_committed;
            }
        }
        if (!parse_err.empty()) {
            std::cerr << " parse_error=" << parse_err;
        }
        std::cerr << "\n--- stdout ---\n" << r.out
                  << "\n--- stderr ---\n" << r.err << "\n--- end ---\n" << std::flush;
        assert(false);
    }
}

void test_pine_anchored_e2e(const std::string& runner, const std::string& pine_plugin,
                            const fs::path& tmp_path) {
    const fs::path warmup = tmp_path / "pine_warmup.csv";
    write_text(warmup, "timestamp,open,high,low,close,volume\n0,100,101,99,100,10\n");

    const fs::path feed = tmp_path / "pine_feed.jsonl";
    write_text(feed,
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":100,\"h\":101,\"l\":99,\"c\":100,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":100,\"h\":100.4,\"l\":99.7,\"c\":100.1,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":180000,\"o\":100.2,\"h\":101.5,\"l\":100.0,\"c\":101.2,\"v\":10}}\n");

    const auto make_pine_args = [&](const fs::path& ledger,
                                    const std::vector<std::string>& extra = {}) {
        std::vector<std::string> a = {
            runner, "run", "--strategy", pine_plugin, "--warmup", warmup.string(),
            "--script-tf", "1", "--mode", "bars", "--symbol", "TEST:MOCK",
            "--syminfo", "mintick=0.01", "--feed", feed.string(),
            "--ledger", ledger.string(), "--order-events"};
        for (const auto& e : extra) a.push_back(e);
        return a;
    };

    const fs::path one_shot_ledger = tmp_path / "pine_oneshot.sqlite3";
    const auto r1 = run_cmd(make_pine_args(one_shot_ledger));
    require_pine_cmd_ok("one_shot", r1, 3);

    const fs::path split_ledger = tmp_path / "pine_split.sqlite3";
    const auto s1 = run_cmd(make_pine_args(split_ledger, {"--max-events", "1"}));
    require_pine_cmd_ok("split_part1", s1, 1);
    const auto s2 = run_cmd(make_pine_args(split_ledger));
    require_pine_cmd_ok("split_part2", s2, 3);

    const auto one_act = run_cmd({runner, "actions", "--ledger", one_shot_ledger.string(), "--after", "0"});
    require_pine_cmd_ok("one_shot_actions", one_act);
    const auto spl_act = run_cmd({runner, "actions", "--ledger", split_ledger.string(), "--after", "0"});
    require_pine_cmd_ok("split_actions", spl_act);
    const auto lines = split_lines(one_act.out);
    const auto slines = split_lines(spl_act.out);
    assert(!lines.empty() && lines == slines);

    std::vector<Json> recs;
    recs.reserve(lines.size());
    for (const auto& l : lines) recs.push_back(parse_json(l));

    PineAnchoredReferenceStrategy host;
    host.set_syminfo_timezone("UTC");
    host.set_chart_timezone("UTC");
    host.set_syminfo_session("24x7");
    assert(host.set_syminfo_string("tickerid", "TEST:MOCK"));
    assert(host.set_syminfo_string("ticker", "MOCK"));
    host.set_syminfo_mintick(0.01);
    pineforge::keep_live_event_window(host, pineforge::NativeEventRetention::Commands);
    const std::vector<pineforge::Bar> wbars = {{100.0, 101.0, 99.0, 100.0, 10.0, 0}};
    const std::vector<pineforge::Bar> lbars = {
        {100.0, 101.0, 99.0, 100.0, 10.0, 60000},
        {100.0, 100.4, 99.7, 100.1, 10.0, 120000},
        {100.2, 101.5, 100.0, 101.2, 10.0, 180000},
    };
    const auto kernel_events = collect_post_warmup_events(host, wbars, lbars);
    assert_journal_matches_kernel_events(kernel_events, recs);

    double kernel_armed_tp = 0.0, kernel_armed_sl = 0.0;
    for (const auto& m : kernel_events) {
        if (m.kind != pineforge::NativeEventKind::Command || !m.command) continue;
        if (const auto* arm = std::get_if<no::ArmedEvent>(&*m.command)) {
            if (const auto* lim = std::get_if<no::Limit>(&arm->definition->request.trigger)) {
                kernel_armed_tp = lim->price;
            } else if (const auto* stp = std::get_if<no::Stop>(&arm->definition->request.trigger)) {
                kernel_armed_sl = stp->price;
            }
        }
    }
    assert(kernel_armed_tp > 100.0 && kernel_armed_sl > 0.0 && kernel_armed_sl < 100.0);

    bool saw_tp_create = false, saw_sl_create = false;
    bool saw_tp_arm = false, saw_sl_arm = false;
    std::uint64_t entry_inc = 0;
    for (const auto& rec : recs) {
        const auto ev = rec.at("event").text();
        if (ev == "order_action") continue;
        const auto& o = rec.at("order");
        if (ev == "order_create") {
            if (o.at("limit_price").kind == Json::Kind::Number) {
                assert(o.at("limit_price").real() != 0.0);
            }
            if (o.at("stop_price").kind == Json::Kind::Number) {
                assert(o.at("stop_price").real() != 0.0);
            }
            if (o.at("id").text() == "L") {
                entry_inc = o.at("incarnation").integer<std::uint64_t>();
            } else if (o.at("id").text() == "X" && o.at("trigger").text() == "limit") {
                assert(o.at("limit_price").kind == Json::Kind::Null);
                assert(o.at("anchor").at("kind").text() == "from_owner_fill");
                assert(o.at("anchor").at("owner_incarnation").integer<std::uint64_t>() == entry_inc);
                saw_tp_create = true;
            } else if (o.at("id").text() == "X" && o.at("trigger").text() == "stop") {
                assert(o.at("stop_price").kind == Json::Kind::Null);
                assert(o.at("anchor").at("kind").text() == "from_owner_fill");
                assert(o.at("anchor").at("owner_incarnation").integer<std::uint64_t>() == entry_inc);
                saw_sl_create = true;
            }
        } else if (ev == "order_arm") {
            if (o.at("id").text() == "X" && o.at("trigger").text() == "limit") {
                assert(o.at("limit_price").real() == kernel_armed_tp);
                assert(o.at("anchor").kind == Json::Kind::Null);
                saw_tp_arm = true;
            } else if (o.at("id").text() == "X" && o.at("trigger").text() == "stop") {
                assert(o.at("stop_price").real() == kernel_armed_sl);
                assert(o.at("anchor").kind == Json::Kind::Null);
                saw_sl_arm = true;
            }
        }
    }
    assert(entry_inc > 0);
    assert(saw_tp_create && saw_sl_create);
    assert(saw_tp_arm && saw_sl_arm);

    // The host lets go of a fill's rows within the bar. The mark of the order reader holds
    // them ("no row above its mark goes", native_host.hpp), so without the Commands override
    // it reads the same events.
    {
        PineAnchoredReferenceStrategy window_host;
        window_host.set_syminfo_timezone("UTC");
        window_host.set_chart_timezone("UTC");
        window_host.set_syminfo_session("24x7");
        assert(window_host.set_syminfo_string("tickerid", "TEST:MOCK"));
        assert(window_host.set_syminfo_string("ticker", "MOCK"));
        window_host.set_syminfo_mintick(0.01);
        const auto window_events = collect_post_warmup_events(window_host, wbars, lbars);
        assert(window_events.size() == kernel_events.size());
        assert_journal_matches_kernel_events(window_events, recs);

        // The rows up to the mark are gone. A reader that has given no mark of its own
        // must be refused by name instead of silently skipping them.
        OrderEventTracker late_tracker;
        expect_refusal([&] {
            std::vector<Event> late_out;
            late_tracker.drain(window_host, {}, 3, "dep", "strat", "TEST:MOCK", "1", late_out);
        }, "kernel command journal retired past tracker cursor");
    }
}
#endif

} // namespace

int main(int argc, char** argv) {
    test_refusals_fail_closed();
    test_named_reasons_and_non_emitted();
    test_fill_order_edge_cases();
    test_cross_drain_decision_coords();

#ifdef PF_TEST_HAS_SOURCE_LAYER
    assert(argc == 4);
#else
    assert(argc == 3);
#endif
    const std::string runner = argv[1];
    const std::string plugin = argv[2];
    TempDir tmp;
    test_caused_cancel_single_run(runner, plugin, tmp.path);
    test_anchored_and_lifecycle_e2e(runner, plugin, tmp.path);
    test_large_nondyadic_exit_order_e2e(runner, plugin, tmp.path);
    test_fill_point_rejects_and_cancel_e2e(runner, plugin, tmp.path);
#ifdef PF_TEST_HAS_SOURCE_LAYER
    test_pine_anchored_e2e(runner, argv[3], tmp.path);
#endif

    const fs::path cfg = tmp.path / "native_config.json";
    write_text(cfg,
        "{\"run\":{\"session_key\":\"order-events-test\",\"run_number\":1},"
        "\"clock\":{\"input_tf\":\"1\",\"script_tf\":\"1\",\"timezone\":\"UTC\","
        "\"session\":\"24x7\",\"chart_timezone\":\"UTC\"},"
        "\"instrument\":{\"ticker\":\"MOCK\",\"tickerid\":\"TEST:MOCK\",\"type\":\"crypto\","
        "\"currency\":\"USD\",\"basecurrency\":\"BTC\",\"description\":\"Mock\",\"volumetype\":\"base\"},"
        "\"execution\":{\"initial_capital\":100000,\"point_value\":1,\"account_fx\":1,"
        "\"price_tick\":0.01,\"slippage_ticks\":0,\"fee_kind\":\"Percent\",\"fee_value\":0,"
        "\"quantity_grid\":null,\"close_execution\":\"NextEligiblePoint\",\"max_abs_units\":5,"
        "\"max_open_lots\":null,\"allowed_open_directions\":3,\"initial_margin_fraction\":null}}\n");

    const fs::path warmup = tmp.path / "warmup.csv";
    write_text(warmup, "timestamp,open,high,low,close,volume\n0,100,101,99,100,10\n");

    const fs::path feed = tmp.path / "feed.jsonl";
    write_text(feed,
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":60000,\"o\":100,\"h\":101,\"l\":99,\"c\":100,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":120000,\"o\":100,\"h\":101,\"l\":98,\"c\":100,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":180000,\"o\":100,\"h\":101,\"l\":96,\"c\":99,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":240000,\"o\":99,\"h\":101,\"l\":98,\"c\":100,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":300000,\"o\":100,\"h\":102,\"l\":99,\"c\":101,\"v\":10}}\n"
        "{\"type\":\"bar\",\"bar\":{\"ts_open\":360000,\"o\":101,\"h\":102,\"l\":100,\"c\":101,\"v\":10}}\n");

    const auto make_run_args = [&](const fs::path& ledger, bool order_events,
                                   const std::vector<std::string>& extra = {}) {
        std::vector<std::string> a = {
            runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
            "--warmup", warmup.string(), "--mode", "bars", "--feed", feed.string(),
            "--ledger", ledger.string()};
        if (order_events) a.push_back("--order-events");
        for (const auto& e : extra) a.push_back(e);
        return a;
    };

    const fs::path live_ledger = tmp.path / "live.sqlite3";
    const auto p1 = run_cmd(make_run_args(live_ledger, true, {"--max-events", "2"}));
    assert(p1.code == 0 && parse_json(p1.out).at("inputs_committed").integer<std::uint64_t>() == 2);
    const auto p2 = run_cmd(make_run_args(live_ledger, true));
    assert(p2.code == 0 && parse_json(p2.out).at("inputs_committed").integer<std::uint64_t>() == 6);
    const auto p3 = run_cmd(make_run_args(live_ledger, true));
    assert(p3.code == 0 && parse_json(p3.out).at("inputs_processed").integer<std::uint64_t>() == 0);
    assert(parse_json(p3.out).at("prefix_skipped").integer<std::uint64_t>() == 6);

    const fs::path replay_ledger = tmp.path / "replay.sqlite3";
    const auto r1 = run_cmd(make_run_args(replay_ledger, true));
    assert(r1.code == 0 && parse_json(r1.out).at("inputs_committed").integer<std::uint64_t>() == 6);

    const fs::path window_ledger = tmp.path / "window.sqlite3";
    const auto w1 = run_cmd(make_run_args(window_ledger, true,
                                          {"--native-event-retention", "window", "--max-events", "2"}));
    assert(w1.code == 0 && parse_json(w1.out).at("inputs_committed").integer<std::uint64_t>() == 2);
    const auto w2 = run_cmd(make_run_args(window_ledger, true,
                                          {"--native-event-retention", "window"}));
    assert(w2.code == 0 && parse_json(w2.out).at("inputs_committed").integer<std::uint64_t>() == 6);

    // Second split point (4 then resume to 6), distinct from one-shot replay (F6).
    const fs::path split4_ledger = tmp.path / "split4.sqlite3";
    const auto s1 = run_cmd(make_run_args(split4_ledger, true, {"--max-events", "4"}));
    assert(s1.code == 0 && parse_json(s1.out).at("inputs_committed").integer<std::uint64_t>() == 4);
    const auto s2 = run_cmd(make_run_args(split4_ledger, true));
    assert(s2.code == 0 && parse_json(s2.out).at("inputs_committed").integer<std::uint64_t>() == 6);

    const auto live_actions = run_cmd({runner, "actions", "--ledger", live_ledger.string(), "--after", "0"});
    const auto replay_actions = run_cmd({runner, "actions", "--ledger", replay_ledger.string(), "--after", "0"});
    const auto window_actions = run_cmd({runner, "actions", "--ledger", window_ledger.string(), "--after", "0"});
    const auto split4_actions = run_cmd({runner, "actions", "--ledger", split4_ledger.string(), "--after", "0"});
    assert(live_actions.code == 0 && replay_actions.code == 0 &&
           window_actions.code == 0 && split4_actions.code == 0);

    const auto live_lines = split_lines(live_actions.out);
    const auto replay_lines = split_lines(replay_actions.out);
    const auto window_lines = split_lines(window_actions.out);
    const auto split4_lines = split_lines(split4_actions.out);
    assert(!live_lines.empty());
    assert(live_lines == replay_lines);
    assert(window_lines == live_lines);
    assert(split4_lines == replay_lines);

    std::size_t creates = 0, replaces = 0, cancels = 0, rejects = 0, fills = 0;
    bool saw_submit_reject = false, saw_replace_reject = false, saw_match_reject = false;
    bool saw_limit_replace_97 = false, saw_stop_cancel = false;
    std::uint64_t mkt_entry_inc = 0, replaced_limit_inc = 0, rev_short_inc = 0;
    std::uint64_t prev_ordinal = 0;
    std::vector<Json> live_records;
    std::vector<Json> live_fill_records;
    for (const auto& line : live_lines) {
        const auto rec = parse_json(line);
        live_records.push_back(rec);
        const auto kind = rec.at("event").text();
        if (kind == "order_action") {
            assert(rec.at("schema_version").text() == "pineforge-native-order-action/v1");
            live_fill_records.push_back(rec);
            ++fills;
            continue;
        }
        assert(rec.at("schema_version").text() == "pineforge-native-order-event/v1");
        const auto ord = rec.at("kernel_ordinal").integer<std::uint64_t>();
        assert(ord > prev_ordinal);
        prev_ordinal = ord;
        assert(rec.at("bar_index").integer<std::int64_t>() >= 1);
        assert(rec.at("timestamp").integer<std::int64_t>() > 0);
        assert(!rec.at("event_id").text().empty());
        const auto& order = rec.at("order");
        if (kind == "order_create") {
            const auto inc = order.at("incarnation").integer<std::uint64_t>();
            assert(inc > 0);
            if (order.at("id").text() == "mkt_entry") mkt_entry_inc = inc;
            if (order.at("id").text() == "rev_short") rev_short_inc = inc;
            ++creates;
        } else if (kind == "order_replace") {
            const auto inc = order.at("incarnation").integer<std::uint64_t>();
            const auto pred = order.at("predecessor_incarnation").integer<std::uint64_t>();
            assert(inc > 0 && pred > 0 && inc != pred);
            assert(order.at("kept_handle").value == "false");
            if (order.at("id").text() == "lim_entry" && order.at("limit_price").real() == 97.0) {
                saw_limit_replace_97 = true;
                replaced_limit_inc = inc;
            }
            ++replaces;
        } else if (kind == "order_cancel") {
            assert_order_cancel_record(rec);
            if (order.at("id").text() == "stp_order" && order.at("trigger").text() == "stop" &&
                order.at("stop_price").real() == 90.0)
                saw_stop_cancel = true;
            ++cancels;
        } else if (kind == "order_reject") {
            const auto stage = order.at("reject_stage").text();
            if (stage == "submit") {
                assert(order.at("incarnation").integer<std::uint64_t>() == 0);
                assert(order.at("id").text() == "bad_limit");
                assert(order.at("reason").text() == "invalid_trigger");
                assert(order.at("reason_code").integer<std::uint64_t>() == 2);
                saw_submit_reject = true;
            } else if (stage == "replace") {
                assert(replaced_limit_inc > 0);
                assert(order.at("incarnation").integer<std::uint64_t>() == replaced_limit_inc);
                assert(order.at("id").text() == "lim_entry");
                assert(order.at("reason").text() == "invalid_trigger");
                assert(order.at("reason_code").integer<std::uint64_t>() == 2);
                saw_replace_reject = true;
            } else if (stage == "match") {
                assert(order.at("incarnation").integer<std::uint64_t>() > 0);
                assert(order.at("id").text() == "cap_entry");
                assert(order.at("reason").text() == "max_abs_units");
                assert(order.at("reason_code").integer<std::uint64_t>() == 2);
                saw_match_reject = true;
            } else {
                assert(false && "unexpected reject_stage");
            }
            ++rejects;
        } else {
            assert(false && "unexpected event kind");
        }
    }
    assert(creates == 6);
    assert(replaces == 1 && saw_limit_replace_97);
    assert(cancels == 1 && saw_stop_cancel);
    assert(rejects == 3 && saw_submit_reject && saw_replace_reject && saw_match_reject);
    assert(fills == 5);
    assert(mkt_entry_inc > 0 && replaced_limit_inc > 0 && rev_short_inc > 0);

    // Pin exact bar-6 reversal record order: two long exits + one short entry
    // on the same ExecutionAppliedEvent, followed by the bar-6 mkt_exit order_create.
    assert(live_records.size() == 16);
    const auto& rev_exit_1 = live_records[12];
    const auto& rev_exit_2 = live_records[13];
    const auto& rev_entry = live_records[14];
    const auto& bar6_create = live_records[15];
    assert(rev_exit_1.at("event").text() == "order_action");
    assert(rev_exit_1.at("order").at("leg").text() == "exit");
    assert(rev_exit_1.at("order").at("action").text() == "sell");
    assert(rev_exit_1.at("order").at("contracts").real() == 1.0);
    assert(rev_exit_1.at("order").at("entry_incarnation").integer<std::uint64_t>() == mkt_entry_inc);
    assert(rev_exit_2.at("event").text() == "order_action");
    assert(rev_exit_2.at("order").at("leg").text() == "exit");
    assert(rev_exit_2.at("order").at("action").text() == "sell");
    assert(rev_exit_2.at("order").at("contracts").real() == 1.0);
    assert(rev_exit_2.at("order").at("entry_incarnation").integer<std::uint64_t>() == replaced_limit_inc);
    assert(rev_entry.at("event").text() == "order_action");
    assert(rev_entry.at("order").at("leg").text() == "entry");
    assert(rev_entry.at("order").at("action").text() == "sell");
    assert(rev_entry.at("order").at("contracts").real() == 1.0);
    assert(rev_entry.at("order").at("id").text() == "rev_short");
    assert(rev_entry.at("order").at("entry_incarnation").integer<std::uint64_t>() == rev_short_inc);
    assert(bar6_create.at("event").text() == "order_create");
    assert(bar6_create.at("order").at("id").text() == "mkt_exit");
    assert(bar6_create.at("order").at("intent").text() == "flatten");

    // Cross-check every record of the 6-bar run against the kernel's native_events() (F5).
    {
        OrderEventsStrategy main_host;
        const auto setup = main_host.configure_native(
            make_test_native_spec("order-events-test", 100000.0, 5.0));
        assert(setup.status == pineforge::NativeSetupStatus::Applied);
        const std::vector<pineforge::Bar> wbars = {{100.0, 101.0, 99.0, 100.0, 10.0, 0}};
        const std::vector<pineforge::Bar> lbars = {
            {100.0, 101.0, 99.0, 100.0, 10.0, 60000},
            {100.0, 101.0, 98.0, 100.0, 10.0, 120000},
            {100.0, 101.0, 96.0, 99.0, 10.0, 180000},
            {99.0, 101.0, 98.0, 100.0, 10.0, 240000},
            {100.0, 102.0, 99.0, 101.0, 10.0, 300000},
            {101.0, 102.0, 100.0, 101.0, 10.0, 360000},
        };
        const auto main_kernel_events = collect_post_warmup_events(main_host, wbars, lbars);
        assert_journal_matches_kernel_events(main_kernel_events, live_records);
    }

    // Baseline run without --order-events keeps fills-only journal unchanged.
    const fs::path fills_ledger = tmp.path / "fills_only.sqlite3";
    const auto f1 = run_cmd(make_run_args(fills_ledger, false));
    assert(f1.code == 0);
    const auto fills_actions = run_cmd({runner, "actions", "--ledger", fills_ledger.string(), "--after", "0"});
    assert(fills_actions.code == 0);
    const auto fill_lines = split_lines(fills_actions.out);
    assert(fill_lines.size() == live_fill_records.size());
    for (std::size_t i = 0; i < fill_lines.size(); ++i) {
        const auto rec = parse_json(fill_lines[i]);
        assert(rec.at("event").text() == "order_action");
        assert(rec.at("schema_version").text() == "pineforge-native-order-action/v1");
        assert(rec.at("sequence").dump() == live_fill_records[i].at("sequence").dump());
        assert(rec.at("timestamp").dump() == live_fill_records[i].at("timestamp").dump());
        assert(rec.at("bar_index").dump() == live_fill_records[i].at("bar_index").dump());
        assert(rec.at("order").dump() == live_fill_records[i].at("order").dump());
    }
    std::cout << "PASS test_native_live_order_events: creates=" << creates
              << " replaces=" << replaces << " cancels=" << cancels
              << " rejects=" << rejects << " fills=" << fills << '\n';
    return 0;
}

#endif
#endif
