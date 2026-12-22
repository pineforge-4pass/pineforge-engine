// SPDX-License-Identifier: Apache-2.0
#pragma once

// Timestamp and bar_index sources for every --order-events journal record kind:
//
// - create (order_create, AcceptedEvent):
//     timestamp : ev.definition->birth.decision_time_lower_bound (runner/order_events.hpp:484)
//     bar_index : drain-step fallback_bar_index (runner/order_events.hpp:483, runner/main.cpp:1081)
// - replace (order_replace, ReplacedEvent):
//     timestamp : ev.successor_definition->birth.decision_time_lower_bound (runner/order_events.hpp:529)
//     bar_index : drain-step fallback_bar_index (runner/order_events.hpp:528, runner/main.cpp:1081)
// - cancel (order_cancel, CancelledEvent):
//     timestamp : ev.decision_time_ms when ev.decision_bar_index >= 0, else same-drain cause
//                 ordinal_coords or drain-step fallback_ts (runner/order_events.hpp:572-582)
//     bar_index : ev.decision_bar_index when >= 0, else same-drain cause ordinal_coords or
//                 drain-step fallback_bar_index (runner/order_events.hpp:571-582)
// - reject (order_reject, submit / replace / match):
//     submit  (RejectedEvent)        : ev.decision_time_ms & ev.decision_bar_index when >= 0,
//                                      else fallback_ts & fallback_bar_index (runner/order_events.hpp:497-501)
//     replace (ReplaceRejectedEvent) : ev.decision_time_ms & ev.decision_bar_index when >= 0,
//                                      else fallback_ts & fallback_bar_index (runner/order_events.hpp:551-555)
//     match   (MatchRejectedEvent)   : ev.cursor.point.effective_time_ms & interval_index (runner/order_events.hpp:610-611)
// - fill (order_action, ExecutionAppliedEvent paired with PreparedFillAction):
//     timestamp : pf_stream_order_action_t::timestamp_ms (runner/main.cpp:1021; src/engine_stream.cpp:25,45)
//     bar_index : pf_stream_order_action_t::bar_index (runner/main.cpp:1022; src/engine_stream.cpp:26,46)
// - arm (order_arm, ArmedEvent):
//     EnrollmentFromApplied : e.cursor.point.effective_time_ms & interval_index (runner/order_events.hpp:812-813)
//     EnrollmentFromCommand : drain-step fallback_ts & fallback_bar_index (runner/order_events.hpp:802-803,815-821)
// - quantity_bound (order_quantity_bound, QuantityBoundEvent):
//     timestamp & bar_index : same-drain ExecutionAppliedEvent cursor via ordinal_coords[ev.source.ordinal],
//                             else drain-step fallback_ts & fallback_bar_index (runner/order_events.hpp:752-758)
// - no_effect (order_no_effect, NoEffectEvent):
//     timestamp & bar_index : ev.cursor.point.effective_time_ms & interval_index (runner/order_events.hpp:704-705)

#include "json.hpp"
#include "store.hpp"
#include "transport.hpp"

#include <pineforge/native_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge::live {

struct PreparedFillAction {
    bool is_entry = false;
    double quantity = 0.0;
    std::uint64_t entry_incarnation = 0;
    Event event;
};

namespace detail_order_events {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

inline Json finite_real_or_null(double value) {
    if (!std::isfinite(value)) return Json{};
    if (value == 0.0) value = 0.0;
    return Json::number(number_text(value));
}

inline Json require_finite_real(double value, const char* context) {
    if (!std::isfinite(value)) {
        throw std::runtime_error(std::string("order-events: nonfinite ") + context);
    }
    return finite_real_or_null(value);
}

inline std::string request_reject_reason_name(pineforge::native_order::RequestRejectReason reason) {
    using R = pineforge::native_order::RequestRejectReason;
    switch (reason) {
    case R::InvalidQuantity: return "invalid_quantity";
    case R::OffGrid: return "off_grid";
    case R::InvalidTrigger: return "invalid_trigger";
    case R::InvalidCapacity: return "invalid_capacity";
    case R::InvalidOwner: return "invalid_owner";
    case R::InvalidQuantityBasis: return "invalid_quantity_basis";
    case R::InvalidGroup: return "invalid_group";
    case R::PlacementAdmission: return "placement_admission";
    }
    throw std::runtime_error(
        "order-events: unknown RequestRejectReason " +
        std::to_string(static_cast<std::uint64_t>(reason)));
}

inline std::string match_reject_reason_name(pineforge::native_order::MatchRejectReason reason) {
    using R = pineforge::native_order::MatchRejectReason;
    switch (reason) {
    case R::NonpositivePrice: return "nonpositive_price";
    case R::OpeningDirection: return "opening_direction";
    case R::MaxAbsUnits: return "max_abs_units";
    case R::MaxOpenLots: return "max_open_lots";
    case R::InitialMargin: return "initial_margin";
    case R::TermsUnresolved: return "terms_unresolved";
    case R::InvalidTerms: return "invalid_terms";
    case R::NoOppositeExposure: return "no_opposite_exposure";
    case R::HostPrecommit: return "host_precommit";
    case R::RiskLimit: return "risk_limit";
    case R::UnrepresentableQuantity: return "unrepresentable_quantity";
    }
    throw std::runtime_error(
        "order-events: unknown MatchRejectReason " +
        std::to_string(static_cast<std::uint64_t>(reason)));
}

inline std::string cancel_reason_name(pineforge::native_order::CancelReason reason) {
    using R = pineforge::native_order::CancelReason;
    switch (reason) {
    case R::User: return "user";
    case R::Group: return "group";
    case R::OwnerGone: return "owner_gone";
    case R::UnsupportedRelation: return "unsupported_relation";
    case R::Superseded: return "superseded";
    }
    throw std::runtime_error(
        "order-events: unknown CancelReason " +
        std::to_string(static_cast<std::uint64_t>(reason)));
}

inline std::string side_action_name(pineforge::native_order::Side side) {
    using S = pineforge::native_order::Side;
    switch (side) {
    case S::Long: return "buy";
    case S::Short: return "sell";
    }
    throw std::runtime_error(
        "order-events: unknown Side " +
        std::to_string(static_cast<std::uint64_t>(side)));
}

inline std::string anchor_rounding_name(pineforge::native_order::NativeAnchorRounding rounding) {
    using R = pineforge::native_order::NativeAnchorRounding;
    switch (rounding) {
    case R::Raw: return "raw";
    case R::HalfUp: return "half_up";
    case R::Directional: return "directional";
    }
    throw std::runtime_error(
        "order-events: unknown NativeAnchorRounding " +
        std::to_string(static_cast<std::uint64_t>(rounding)));
}

inline Json order_terms_json(std::uint64_t incarnation,
                             const pineforge::native_order::Request& req,
                             bool require_valid_terms) {
    namespace no = pineforge::native_order;
    if (req.intent.valueless_by_exception()) {
        throw std::runtime_error("order-events: Request intent variant is valueless");
    }
    if (req.trigger.valueless_by_exception()) {
        throw std::runtime_error("order-events: Request trigger variant is valueless");
    }
    if (req.anchor.valueless_by_exception()) {
        throw std::runtime_error("order-events: Request anchor variant is valueless");
    }
    if (req.owner.valueless_by_exception()) {
        throw std::runtime_error("order-events: Request owner variant is valueless");
    }
    const auto real_field = [&](double value, const char* name) {
        return require_valid_terms ? require_finite_real(value, name) : finite_real_or_null(value);
    };

    std::string intent_name;
    Json action_json;
    Json qty_json;
    bool reduce_only = false;

    static_assert(std::variant_size_v<no::OrderIntent> == 6,
                  "order-events: update OrderIntent visitor for new alternative");
    std::visit(Overloaded{
        [&](const no::Flatten&) {
            intent_name = "flatten";
            reduce_only = true;
        },
        [&](const no::Reduce& intent) {
            intent_name = "reduce";
            reduce_only = true;
            if (intent.size.valueless_by_exception()) {
                throw std::runtime_error("order-events: Reduce size variant is valueless");
            }
            static_assert(std::variant_size_v<no::ReductionSize> == 3,
                          "order-events: update ReductionSize visitor for new alternative");
            std::visit(Overloaded{
                [&](const no::ExplicitUnits& u) {
                    qty_json = real_field(u.units, "Reduce::ExplicitUnits::units");
                },
                [&](const no::OwnerOpenedUnits&) {},
                [&](const no::ScopeFraction&) {},
            }, intent.size);
        },
        [&](const no::Transact& intent) {
            intent_name = "transact";
            if (std::isfinite(intent.signed_units) && intent.signed_units != 0.0) {
                action_json = Json::string(intent.signed_units > 0.0 ? "buy" : "sell");
                qty_json = finite_real_or_null(std::abs(intent.signed_units));
            } else if (require_valid_terms) {
                throw std::runtime_error("order-events: Transact has zero or nonfinite signed_units");
            } else {
                qty_json = finite_real_or_null(intent.signed_units);
            }
        },
        [&](const no::ReverseTo& intent) {
            intent_name = "reverse_to";
            if (std::isfinite(intent.signed_units) && intent.signed_units != 0.0) {
                action_json = Json::string(intent.signed_units > 0.0 ? "buy" : "sell");
                qty_json = finite_real_or_null(std::abs(intent.signed_units));
            } else if (require_valid_terms && !std::isfinite(intent.signed_units)) {
                throw std::runtime_error("order-events: ReverseTo has nonfinite signed_units");
            } else {
                qty_json = finite_real_or_null(intent.signed_units);
            }
        },
        [&](const no::HostSized& intent) {
            switch (intent.kind) {
            case no::HostSizedKind::Open:
                reduce_only = false;
                intent_name = "host_sized_open";
                break;
            case no::HostSizedKind::Close:
                reduce_only = true;
                intent_name = "host_sized_close";
                break;
            }
            if (intent_name.empty()) {
                throw std::runtime_error(
                    "order-events: unknown HostSizedKind " +
                    std::to_string(static_cast<std::uint64_t>(intent.kind)));
            }
            if (intent.side) {
                action_json = Json::string(side_action_name(*intent.side));
            } else if (require_valid_terms && !reduce_only) {
                throw std::runtime_error("order-events: HostSized Open missing side");
            }
        },
        [&](const no::Sized& intent) {
            intent_name = "sized";
            action_json = Json::string(side_action_name(intent.side));
        },
    }, req.intent);

    bool anchored = false;
    Json anchor_json;
    static_assert(std::variant_size_v<no::TriggerAnchor> == 2,
                  "order-events: update TriggerAnchor visitor for new alternative");
    std::visit(Overloaded{
        [&](const no::Absolute&) {},
        [&](const no::FromOwnerFill& anchor) {
            anchored = true;
            Json owner_inc_json;
            if (const auto* wait = std::get_if<no::WaitForApplied>(&req.owner)) {
                if (wait->parent.incarnation != 0) {
                    owner_inc_json = Json::number(std::to_string(wait->parent.incarnation));
                } else if (require_valid_terms) {
                    throw std::runtime_error(
                        "order-events: FromOwnerFill anchor has zero WaitForApplied parent incarnation");
                }
            } else if (require_valid_terms) {
                throw std::runtime_error(
                    "order-events: FromOwnerFill anchor requires WaitForApplied owner");
            }
            anchor_json = Json::object({
                {"kind", Json::string("from_owner_fill")},
                {"offset", real_field(anchor.offset, "FromOwnerFill::offset")},
                {"owner_incarnation", std::move(owner_inc_json)},
                {"rounding", Json::string(anchor_rounding_name(anchor.rounding))},
                {"ticks", Json::boolean(anchor.ticks)},
            });
        },
    }, req.anchor);

    std::string trigger_name;
    Json limit_price, stop_price, trail_offset, trail_arm_price;

    static_assert(std::variant_size_v<no::Trigger> == 5,
                  "order-events: update Trigger visitor for new alternative");
    std::visit(Overloaded{
        [&](const no::Market&) {
            if (anchored && require_valid_terms) {
                throw std::runtime_error("order-events: anchored Market trigger is invalid");
            }
            trigger_name = "market";
        },
        [&](const no::Limit& trigger) {
            trigger_name = "limit";
            if (anchored) {
                if (trigger.price == 0.0) {
                    limit_price = Json{};
                } else if (require_valid_terms) {
                    throw std::runtime_error("order-events: anchored Limit has nonzero price");
                } else {
                    limit_price = finite_real_or_null(trigger.price);
                }
            } else {
                limit_price = real_field(trigger.price, "Limit::price");
            }
        },
        [&](const no::Stop& trigger) {
            trigger_name = "stop";
            if (anchored) {
                if (trigger.price == 0.0) {
                    stop_price = Json{};
                } else if (require_valid_terms) {
                    throw std::runtime_error("order-events: anchored Stop has nonzero price");
                } else {
                    stop_price = finite_real_or_null(trigger.price);
                }
            } else {
                stop_price = real_field(trigger.price, "Stop::price");
            }
        },
        [&](const no::StopLimit& trigger) {
            if (anchored && require_valid_terms) {
                throw std::runtime_error("order-events: anchored StopLimit trigger is invalid");
            }
            trigger_name = "stop_limit";
            stop_price = real_field(trigger.stop, "StopLimit::stop");
            limit_price = real_field(trigger.limit, "StopLimit::limit");
        },
        [&](const no::Trail& trigger) {
            trigger_name = "trail";
            trail_offset = real_field(trigger.offset, "Trail::offset");
            if (anchored) {
                if (!trigger.arm_price || *trigger.arm_price == 0.0) {
                    trail_arm_price = Json{};
                } else if (require_valid_terms) {
                    throw std::runtime_error("order-events: anchored Trail has nonzero arm_price");
                } else {
                    trail_arm_price = finite_real_or_null(*trigger.arm_price);
                }
            } else if (trigger.arm_price) {
                trail_arm_price = real_field(*trigger.arm_price, "Trail::arm_price");
            }
        },
    }, req.trigger);

    return Json::object({
        {"action", std::move(action_json)},
        {"anchor", std::move(anchor_json)},
        {"comment", Json::string(req.comment)},
        {"id", Json::string(req.label)},
        {"incarnation", Json::number(std::to_string(incarnation))},
        {"intent", Json::string(intent_name)},
        {"limit_price", std::move(limit_price)},
        {"quantity", std::move(qty_json)},
        {"reduce_only", Json::boolean(reduce_only)},
        {"stop_price", std::move(stop_price)},
        {"trail_arm_price", std::move(trail_arm_price)},
        {"trail_offset", std::move(trail_offset)},
        {"trigger", Json::string(trigger_name)},
    });
}

} // namespace detail_order_events

class OrderEventTracker {
public:
    void sync_after_warmup(pineforge::NativeStrategyHost& host) {
        event_cursor_ = 0;
        const auto ws = host.native_order_event_window_start();
        if (ws > 1) event_cursor_ = ws - 1;
        for (const auto& m : host.native_order_events(event_cursor_)) {
            event_cursor_ = std::max(event_cursor_, m.ordinal);
        }
        host.native_acknowledge_order_events(event_cursor_);
    }

    void drain(pineforge::NativeStrategyHost& host,
               const std::vector<PreparedFillAction>& fills,
               std::int64_t fallback_bar_index,
               const std::string& deployment,
               const std::string& strategy_name,
               const std::string& symbol,
               const std::string& timeframe,
               std::vector<Event>& out) {
        const auto ws = host.native_order_event_window_start();
        if (ws > 1 && ws - 1 > event_cursor_) {
            throw std::runtime_error(
                "order-events: kernel command journal retired past tracker cursor (window_start=" +
                std::to_string(ws) + ", cursor=" + std::to_string(event_cursor_) + ")");
        }
        const auto market_events = host.native_order_events(event_cursor_);
        const std::int64_t fallback_ts = host.native_decision_floor();
        drain_events(market_events, fallback_ts, fills, fallback_bar_index,
                     deployment, strategy_name, symbol, timeframe, out);
        host.native_acknowledge_order_events(event_cursor_);
    }

    void drain_events(const std::vector<pineforge::NativeMarketEvent>& market_events,
                      std::int64_t fallback_ts,
                      const std::vector<PreparedFillAction>& fills,
                      std::int64_t fallback_bar_index,
                      const std::string& deployment,
                      const std::string& strategy_name,
                      const std::string& symbol,
                      const std::string& timeframe,
                      std::vector<Event>& out) {
        namespace no = pineforge::native_order;
        using namespace detail_order_events;

        std::size_t fill_idx = 0;
        std::uint64_t next_cursor = event_cursor_;
        std::map<std::uint64_t, std::pair<std::int64_t, std::int64_t>> ordinal_coords;
        std::map<std::uint64_t, double> bound_quantities;

        const auto emit_record = [&](const char* kind, std::uint64_t ordinal,
                                     std::int64_t bar_index, std::int64_t timestamp_ms,
                                     Json order_obj) {
            std::string id = sha256_hex(
                deployment + ":order-event:" + std::to_string(ordinal) + ":" + kind);
            Json payload = Json::object({
                {"bar_index", Json::number(std::to_string(bar_index))},
                {"deployment", Json::string(deployment)},
                {"event", Json::string(kind)},
                {"event_id", Json::string(id)},
                {"kernel_ordinal", Json::number(std::to_string(ordinal))},
                {"order", std::move(order_obj)},
                {"schema_version", Json::string("pineforge-native-order-event/v1")},
                {"strategy", Json::string(strategy_name)},
                {"symbol", Json::string(symbol)},
                {"timeframe", Json::string(timeframe)},
                {"timestamp", Json::number(std::to_string(timestamp_ms))},
            });
            out.push_back({id, payload.dump(), std::nullopt, id});
        };

        for (const auto& m : market_events) {
            next_cursor = std::max(next_cursor, m.ordinal);
            bool is_command = false;
            switch (m.kind) {
            case pineforge::NativeEventKind::Driver:
            case pineforge::NativeEventKind::Account:
                continue;
            case pineforge::NativeEventKind::Command:
                is_command = true;
                break;
            }
            if (!is_command) {
                throw std::runtime_error(
                    "order-events: unknown NativeEventKind " +
                    std::to_string(static_cast<std::uint64_t>(m.kind)) +
                    " at ordinal " + std::to_string(m.ordinal));
            }
            if (!m.command) {
                throw std::runtime_error(
                    "order-events: Command market event missing payload at ordinal " +
                    std::to_string(m.ordinal));
            }
            if (m.command->valueless_by_exception()) {
                throw std::runtime_error(
                    "order-events: CommandEvent variant is valueless at ordinal " +
                    std::to_string(m.ordinal));
            }

            static_assert(std::variant_size_v<no::CommandEvent> == 19,
                          "order-events: update CommandEvent visitor for new alternative");
            std::visit(Overloaded{
                [&](const no::AcceptedEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: AcceptedEvent has zero ordinal");
                    }
                    if (!ev.definition) {
                        throw std::runtime_error("order-events: AcceptedEvent missing definition");
                    }
                    const std::uint64_t inc = ev.definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error("order-events: AcceptedEvent has zero incarnation");
                    }
                    emit_record("order_create", ev.ordinal, fallback_bar_index,
                                ev.definition->birth.decision_time_lower_bound,
                                order_terms_json(inc, ev.definition->request, true));
                },
                [&](const no::RejectedEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: RejectedEvent has zero ordinal");
                    }
                    const auto code = static_cast<std::uint64_t>(ev.reason);
                    const auto reason_text = request_reject_reason_name(ev.reason);
                    auto order = order_terms_json(0, ev.request, false);
                    order.members["reason"] = Json::string(reason_text);
                    order.members["reason_code"] = Json::number(std::to_string(code));
                    order.members["reject_stage"] = Json::string("submit");
                    const std::int64_t bar = ev.decision_bar_index >= 0
                        ? static_cast<std::int64_t>(ev.decision_bar_index) : fallback_bar_index;
                    const std::int64_t ts = ev.decision_bar_index >= 0
                        ? ev.decision_time_ms : fallback_ts;
                    emit_record("order_reject", ev.ordinal, bar, ts, std::move(order));
                },
                [&](const no::ReplacedEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: ReplacedEvent has zero ordinal");
                    }
                    if (!ev.predecessor_definition) {
                        throw std::runtime_error(
                            "order-events: ReplacedEvent missing predecessor_definition");
                    }
                    if (!ev.successor_definition) {
                        throw std::runtime_error(
                            "order-events: ReplacedEvent missing successor_definition");
                    }
                    const std::uint64_t pred = ev.predecessor_definition->handle.incarnation;
                    const std::uint64_t inc = ev.successor_definition->handle.incarnation;
                    if (pred == 0) {
                        throw std::runtime_error(
                            "order-events: ReplacedEvent has zero predecessor incarnation");
                    }
                    if (inc == 0) {
                        throw std::runtime_error(
                            "order-events: ReplacedEvent has zero successor incarnation");
                    }
                    auto order = order_terms_json(inc, ev.successor_definition->request, true);
                    order.members["kept_handle"] = Json::boolean(ev.kept_handle());
                    order.members["predecessor_incarnation"] = Json::number(std::to_string(pred));
                    emit_record("order_replace", ev.ordinal, fallback_bar_index,
                                ev.successor_definition->birth.decision_time_lower_bound,
                                std::move(order));
                },
                [&](const no::ReplaceRejectedEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: ReplaceRejectedEvent has zero ordinal");
                    }
                    if (!ev.live_definition) {
                        throw std::runtime_error(
                            "order-events: ReplaceRejectedEvent missing live_definition");
                    }
                    const std::uint64_t inc = ev.live_definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error(
                            "order-events: ReplaceRejectedEvent has zero target incarnation");
                    }
                    const auto code = static_cast<std::uint64_t>(ev.reason);
                    const auto reason_text = request_reject_reason_name(ev.reason);
                    auto order = order_terms_json(inc, ev.attempted, false);
                    order.members["reason"] = Json::string(reason_text);
                    order.members["reason_code"] = Json::number(std::to_string(code));
                    order.members["reject_stage"] = Json::string("replace");
                    const std::int64_t bar = ev.decision_bar_index >= 0
                        ? static_cast<std::int64_t>(ev.decision_bar_index) : fallback_bar_index;
                    const std::int64_t ts = ev.decision_bar_index >= 0
                        ? ev.decision_time_ms : fallback_ts;
                    emit_record("order_reject", ev.ordinal, bar, ts, std::move(order));
                },
                [&](const no::CancelledEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: CancelledEvent has zero ordinal");
                    }
                    if (!ev.definition) {
                        throw std::runtime_error("order-events: CancelledEvent missing definition");
                    }
                    const std::uint64_t inc = ev.definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error("order-events: CancelledEvent has zero incarnation");
                    }
                    if (ev.cause && ev.cause->ordinal == 0) {
                        throw std::runtime_error("order-events: CancelledEvent has zero cause ordinal");
                    }
                    std::int64_t bar = fallback_bar_index;
                    std::int64_t ts = fallback_ts;
                    if (ev.decision_bar_index >= 0) {
                        bar = static_cast<std::int64_t>(ev.decision_bar_index);
                        ts = ev.decision_time_ms;
                    } else if (ev.cause) {
                        const auto found = ordinal_coords.find(ev.cause->ordinal);
                        if (found != ordinal_coords.end()) {
                            bar = found->second.first;
                            ts = found->second.second;
                        }
                    }
                    const auto code = static_cast<std::uint64_t>(ev.reason);
                    const auto reason_text = cancel_reason_name(ev.reason);
                    auto order = order_terms_json(inc, ev.definition->request, true);
                    order.members["cause_ordinal"] = ev.cause
                        ? Json::number(std::to_string(ev.cause->ordinal)) : Json{};
                    order.members["reason"] = Json::string(reason_text);
                    order.members["reason_code"] = Json::number(std::to_string(code));
                    emit_record("order_cancel", ev.ordinal, bar, ts, std::move(order));
                },
                [&](const no::MatchRejectedEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: MatchRejectedEvent has zero ordinal");
                    }
                    if (!ev.definition) {
                        throw std::runtime_error("order-events: MatchRejectedEvent missing definition");
                    }
                    const std::uint64_t inc = ev.definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error(
                            "order-events: MatchRejectedEvent has zero incarnation");
                    }
                    const auto code = static_cast<std::uint64_t>(ev.reason);
                    const auto reason_text = match_reject_reason_name(ev.reason);
                    auto order = order_terms_json(inc, ev.definition->request, true);
                    order.members["reason"] = Json::string(reason_text);
                    order.members["reason_code"] = Json::number(std::to_string(code));
                    order.members["reject_stage"] = Json::string("match");
                    emit_record("order_reject", ev.ordinal, ev.cursor.point.interval_index,
                                ev.cursor.point.effective_time_ms, std::move(order));
                },
                [&](const no::ExecutionAppliedEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent has zero ordinal");
                    }
                    if (!ev.definition) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent missing definition");
                    }
                    const std::uint64_t inc = ev.definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent has zero incarnation");
                    }
                    // Lots below zero can bring the sum of a fill's cuts to 0 or below.
                    if (!std::isfinite(ev.closed_units) || (ev.closed_units < 0.0 && !ev.closed_trade_count)) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent has invalid closed_units");
                    }
                    if (!std::isfinite(ev.opened_units)) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent has invalid opened_units");
                    }
                    if (ev.closed_units > 0.0 && !ev.closed_trade_count) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent closed_units / closed_trade_count mismatch at ordinal " +
                            std::to_string(ev.ordinal));
                    }
                    ordinal_coords[ev.ordinal] = {
                        ev.cursor.point.interval_index, ev.cursor.point.effective_time_ms};
                    for (std::size_t closed_i = 0; closed_i < ev.closed_trade_count; ++closed_i) {
                        if (fill_idx >= fills.size()) {
                            throw std::runtime_error(
                                "order-events: ExecutionAppliedEvent expected " +
                                std::to_string(ev.closed_trade_count) +
                                " exit fills but fill buffer exhausted at ordinal " +
                                std::to_string(ev.ordinal));
                        }
                        if (fills[fill_idx].is_entry) {
                            throw std::runtime_error(
                                "order-events: ExecutionAppliedEvent expected exit fill but got entry fill at ordinal " +
                                std::to_string(ev.ordinal));
                        }
                        out.push_back(fills[fill_idx].event);
                        ++fill_idx;
                    }
                    if (ev.opened_units != 0.0) {
                        if (ev.opened_lot_incarnation == 0) {
                            throw std::runtime_error(
                                "order-events: ExecutionAppliedEvent opened_units nonzero with zero opened_lot_incarnation at ordinal " +
                                std::to_string(ev.ordinal));
                        }
                        if (fill_idx >= fills.size()) {
                            throw std::runtime_error(
                                "order-events: ExecutionAppliedEvent expected entry fill for incarnation " +
                                std::to_string(ev.opened_lot_incarnation) +
                                " but fill buffer exhausted at ordinal " +
                                std::to_string(ev.ordinal));
                        }
                        if (!fills[fill_idx].is_entry) {
                            throw std::runtime_error(
                                "order-events: ExecutionAppliedEvent expected entry fill but got exit fill at ordinal " +
                                std::to_string(ev.ordinal));
                        }
                        if (fills[fill_idx].entry_incarnation != ev.opened_lot_incarnation) {
                            throw std::runtime_error(
                                "order-events: ExecutionAppliedEvent entry fill incarnation mismatch: expected " +
                                std::to_string(ev.opened_lot_incarnation) + " got " +
                                std::to_string(fills[fill_idx].entry_incarnation) + " at ordinal " +
                                std::to_string(ev.ordinal));
                        }
                        out.push_back(fills[fill_idx].event);
                        ++fill_idx;
                    } else if (ev.opened_lot_incarnation != 0) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent zero opened_units with nonzero opened_lot_incarnation at ordinal " +
                            std::to_string(ev.ordinal));
                    }
                },
                [&](const no::NotWorkingEvent&) {},
                [&](const no::InvalidHandleEvent&) {},
                [&](const no::NoEffectEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: NoEffectEvent has zero ordinal");
                    }
                    if (!ev.definition) {
                        throw std::runtime_error("order-events: NoEffectEvent missing definition");
                    }
                    const std::uint64_t inc = ev.definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error("order-events: NoEffectEvent has zero incarnation");
                    }
                    emit_record("order_no_effect", ev.ordinal, ev.cursor.point.interval_index,
                                ev.cursor.point.effective_time_ms,
                                order_terms_json(inc, ev.definition->request, true));
                },
                [&](const no::CloseBoundEvent&) {},
                [&](const no::ActivatedEvent&) {},
                [&](const no::ReservationReducedEvent&) {},
                [&](const no::DeferredGroupAdjustmentEvent&) {},
                [&](const no::QuantityBoundEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent has zero ordinal");
                    }
                    if (!ev.definition) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent missing definition");
                    }
                    const std::uint64_t inc = ev.definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent has zero incarnation");
                    }
                    if (ev.source.ordinal == 0) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent has zero source ordinal");
                    }
                    if (!std::isfinite(ev.source_units) || ev.source_units <= 0.0) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent has invalid source_units");
                    }
                    if (!std::isfinite(ev.pending_total) || ev.pending_total < 0.0) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent has invalid pending_total");
                    }
                    if (!std::isfinite(ev.effective_deduction) || ev.effective_deduction < 0.0) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent has invalid effective_deduction");
                    }
                    if (ev.remaining.valueless_by_exception()) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent remaining variant is valueless");
                    }
                    const auto* units = std::get_if<no::RemainingProjectionUnits>(&ev.remaining);
                    if (!units || !std::isfinite(units->q) || units->q < 0.0) {
                        throw std::runtime_error(
                            "order-events: QuantityBoundEvent has invalid remaining units");
                    }
                    bound_quantities[ev.ordinal] = units->q;
                    std::int64_t bar = fallback_bar_index;
                    std::int64_t ts = fallback_ts;
                    const auto found = ordinal_coords.find(ev.source.ordinal);
                    if (found != ordinal_coords.end()) {
                        bar = found->second.first;
                        ts = found->second.second;
                    }
                    auto order = order_terms_json(inc, ev.definition->request, true);
                    order.members["effective_deduction"] = require_finite_real(
                        ev.effective_deduction, "QuantityBoundEvent::effective_deduction");
                    order.members["pending_total"] = require_finite_real(
                        ev.pending_total, "QuantityBoundEvent::pending_total");
                    order.members["quantity"] = require_finite_real(
                        units->q, "QuantityBoundEvent::remaining");
                    order.members["source_ordinal"] =
                        Json::number(std::to_string(ev.source.ordinal));
                    order.members["source_units"] = require_finite_real(
                        ev.source_units, "QuantityBoundEvent::source_units");
                    emit_record("order_quantity_bound", ev.ordinal, bar, ts, std::move(order));
                },
                [&](const no::ArmedEvent& ev) {
                    if (ev.ordinal == 0) {
                        throw std::runtime_error("order-events: ArmedEvent has zero ordinal");
                    }
                    if (!ev.definition) {
                        throw std::runtime_error("order-events: ArmedEvent missing definition");
                    }
                    const std::uint64_t inc = ev.definition->handle.incarnation;
                    if (inc == 0) {
                        throw std::runtime_error("order-events: ArmedEvent has zero incarnation");
                    }
                    if (std::holds_alternative<no::FromOwnerFill>(ev.definition->request.anchor)) {
                        throw std::runtime_error(
                            "order-events: ArmedEvent definition still has FromOwnerFill anchor");
                    }
                    if (ev.before.valueless_by_exception()) {
                        throw std::runtime_error(
                            "order-events: ArmedEvent before authority is valueless");
                    }
                    const auto* wait = std::get_if<no::Wait>(&ev.before);
                    if (!wait || wait->parent.incarnation == 0) {
                        throw std::runtime_error(
                            "order-events: ArmedEvent missing Wait parent incarnation");
                    }
                    if (ev.enrollment.valueless_by_exception()) {
                        throw std::runtime_error(
                            "order-events: ArmedEvent enrollment variant is valueless");
                    }
                    static_assert(std::variant_size_v<no::Enrollment> == 2,
                                  "order-events: update Enrollment visitor for new alternative");
                    std::int64_t bar = fallback_bar_index;
                    std::int64_t ts = fallback_ts;
                    std::uint64_t cause_ord = 0;
                    std::visit(Overloaded{
                        [&](const no::EnrollmentFromApplied& e) {
                            if (e.cause.ordinal == 0) {
                                throw std::runtime_error(
                                    "order-events: ArmedEvent has zero enrollment cause ordinal");
                            }
                            cause_ord = e.cause.ordinal;
                            bar = e.cursor.point.interval_index;
                            ts = e.cursor.point.effective_time_ms;
                        },
                        [&](const no::EnrollmentFromCommand& e) {
                            if (e.accepted.ordinal == 0) {
                                throw std::runtime_error(
                                    "order-events: ArmedEvent has zero enrollment accepted ordinal");
                            }
                            cause_ord = e.accepted.ordinal;
                        },
                    }, ev.enrollment);
                    auto order = order_terms_json(inc, ev.definition->request, true);
                    if (ev.quantity_resolution) {
                        if (ev.quantity_resolution->ordinal == 0) {
                            throw std::runtime_error(
                                "order-events: ArmedEvent has zero quantity_resolution ordinal");
                        }
                        const auto qit = bound_quantities.find(ev.quantity_resolution->ordinal);
                        if (qit == bound_quantities.end()) {
                            throw std::runtime_error(
                                "order-events: ArmedEvent references unknown quantity_resolution ordinal " +
                                std::to_string(ev.quantity_resolution->ordinal));
                        }
                        order.members["quantity"] = require_finite_real(
                            qit->second, "ArmedEvent::quantity");
                        order.members["quantity_resolution_ordinal"] =
                            Json::number(std::to_string(ev.quantity_resolution->ordinal));
                    } else {
                        order.members["quantity_resolution_ordinal"] = Json{};
                    }
                    order.members["cause_ordinal"] = Json::number(std::to_string(cause_ord));
                    order.members["owner_incarnation"] =
                        Json::number(std::to_string(wait->parent.incarnation));
                    emit_record("order_arm", ev.ordinal, bar, ts, std::move(order));
                },
                [&](const no::TermsResolvedEvent&) {},
                // The call's fill reaches `out` through the ExecutionAppliedEvent the receipt
                // names (`applied`); the v1 order-event schema has no margin call record.
                [&](const no::MarginCallReceipt&) {},
                [&](const no::NativeRiskEvent&) {},
            }, *m.command);
        }
        if (fill_idx != fills.size()) {
            throw std::runtime_error(
                "order-events: unpaired fill actions remaining after drain: " +
                std::to_string(fills.size() - fill_idx));
        }
        event_cursor_ = next_cursor;
    }

private:
    std::uint64_t event_cursor_ = 0;
};

} // namespace pineforge::live
