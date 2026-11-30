// SPDX-License-Identifier: Apache-2.0
#ifdef PF_TEST_ORDER_EVENTS_PLUGIN

#include <pineforge/native_host.hpp>

#include <cassert>
#include <cstdint>
#include <optional>
#include <string>

namespace {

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
        oca_win_applied_ordinal_ = 0;
    }

    void on_native_applied(const pineforge::native_order::ExecutionAppliedEvent& ev,
                           const pineforge::NativeDecisionContext&) override {
        if (ev.definition && ev.definition->request.label == "oca_win") {
            oca_win_applied_ordinal_ = ev.ordinal;
        }
    }

    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext& ctx) override {
        const int idx = ctx.coordinate.interval_index;
        if (bar.open >= 190.0) {
            if (idx == 1) {
                auto win = make_transact(
                    "oca_win", "oca winner", 1.0, pineforge::native_order::Market{});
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
            bad_rep.price = -5.0;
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
            bad.price = -5.0;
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
    std::uint64_t oca_win_applied_ordinal_ = 0;
};

} // namespace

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

    // All 12 non-emitted CommandEvent alternatives + Driver + Account are accepted silently.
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
        make_cmd_event(ord++, no::NoEffectEvent{}),
        make_cmd_event(ord++, no::CloseBoundEvent{}),
        make_cmd_event(ord++, no::ActivatedEvent{}),
        make_cmd_event(ord++, no::ReservationReducedEvent{}),
        make_cmd_event(ord++, no::DeferredGroupAdjustmentEvent{}),
        make_cmd_event(ord++, no::QuantityBoundEvent{}),
        make_cmd_event(ord++, no::ArmedEvent{}),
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

    // Edge case 3a: leftover fill flushed right after the last ExecutionAppliedEvent,
    // before a trailing lifecycle event in the same drain.
    {
        const auto app_def = make_test_def(11, 29, 60000, make_test_request("last_app", 1.0));
        const auto tail_def = make_test_def(12, 31, 120000, make_test_request("tail_ord", 1.0));
        no::ExecutionAppliedEvent app{};
        app.ordinal = 30;
        app.definition = app_def;
        app.opened_units = 1.0;
        app.opened_lot_incarnation = 11;
        app.terminal = true;
        app.cursor.point.interval_index = 3;
        app.cursor.point.effective_time_ms = 180000;

        no::AcceptedEvent tail_acc{};
        tail_acc.ordinal = 31;
        tail_acc.definition = tail_def;

        std::vector<Event> out;
        drain_one(
            {make_cmd_event(30, app), make_cmd_event(31, tail_acc)},
            {make_fill("matched_fill", true, 1.0, 11),
             make_fill("leftover_fill", true, 0.5, 999)},
            out);
        assert(out.size() == 3);
        assert(out[0].id == "matched_fill");
        assert(out[1].id == "leftover_fill");
        assert(parse_json(out[2].payload).at("event").text() == "order_create");
        assert(parse_json(out[2].payload).at("kernel_ordinal").integer<std::uint64_t>() == 31);
    }

    // Edge case 3b: leftover fill flushed at drain end when no ExecutionAppliedEvent occurred.
    {
        const auto only_def = make_test_def(13, 40, 180000, make_test_request("only_ord", 1.0));
        no::AcceptedEvent only_acc{};
        only_acc.ordinal = 40;
        only_acc.definition = only_def;

        std::vector<Event> out;
        drain_one(
            {make_cmd_event(40, only_acc)},
            {make_fill("orphan_fill", true, 1.0, 888)},
            out);
        assert(out.size() == 2);
        assert(parse_json(out[0].payload).at("event").text() == "order_create");
        assert(parse_json(out[0].payload).at("kernel_ordinal").integer<std::uint64_t>() == 40);
        assert(out[1].id == "orphan_fill");
    }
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

    const auto run_once = [&](const fs::path& ledger) {
        return run_cmd({
            runner, "run", "--strategy", plugin, "--native-config", cfg.string(),
            "--warmup", warmup.string(), "--mode", "bars", "--feed", feed.string(),
            "--ledger", ledger.string(), "--order-events"});
    };

    const fs::path single_ledger = tmp_path / "caused_single.sqlite3";
    const auto s1 = run_once(single_ledger);
    assert(s1.code == 0 && parse_json(s1.out).at("inputs_committed").integer<std::uint64_t>() == 2);

    const fs::path replay_ledger = tmp_path / "caused_replay.sqlite3";
    const auto r1 = run_once(replay_ledger);
    assert(r1.code == 0 && parse_json(r1.out).at("inputs_committed").integer<std::uint64_t>() == 2);

    const auto single_actions = run_cmd({runner, "actions", "--ledger", single_ledger.string(), "--after", "0"});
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

} // namespace

int main(int argc, char** argv) {
    test_refusals_fail_closed();
    test_named_reasons_and_non_emitted();
    test_fill_order_edge_cases();

    assert(argc == 3);
    const std::string runner = argv[1];
    const std::string plugin = argv[2];
    TempDir tmp;
    test_caused_cancel_single_run(runner, plugin, tmp.path);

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
    const auto w1 = run_cmd(make_run_args(window_ledger, true, {"--native-event-retention", "window"}));
    assert(w1.code == 0 && parse_json(w1.out).at("inputs_committed").integer<std::uint64_t>() == 6);

    const fs::path single_ledger = tmp.path / "single.sqlite3";
    const auto s1 = run_cmd(make_run_args(single_ledger, true));
    assert(s1.code == 0 && parse_json(s1.out).at("inputs_committed").integer<std::uint64_t>() == 6);

    const auto live_actions = run_cmd({runner, "actions", "--ledger", live_ledger.string(), "--after", "0"});
    const auto replay_actions = run_cmd({runner, "actions", "--ledger", replay_ledger.string(), "--after", "0"});
    const auto window_actions = run_cmd({runner, "actions", "--ledger", window_ledger.string(), "--after", "0"});
    const auto single_actions = run_cmd({runner, "actions", "--ledger", single_ledger.string(), "--after", "0"});
    assert(live_actions.code == 0 && replay_actions.code == 0 &&
           window_actions.code == 0 && single_actions.code == 0);

    const auto live_lines = split_lines(live_actions.out);
    const auto replay_lines = split_lines(replay_actions.out);
    const auto window_lines = split_lines(window_actions.out);
    const auto single_lines = split_lines(single_actions.out);
    assert(!live_lines.empty());
    assert(live_lines == replay_lines);
    assert(window_lines == live_lines);
    assert(single_lines == replay_lines);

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
