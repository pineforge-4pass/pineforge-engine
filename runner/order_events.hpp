// SPDX-License-Identifier: Apache-2.0
#pragma once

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
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setprecision(17) << value;
    return Json::number(s.str());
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
    const auto real_field = [&](double value, const char* name) {
        return require_valid_terms ? require_finite_real(value, name) : finite_real_or_null(value);
    };

    std::string intent_name;
    Json action_json;
    Json qty_json;
    bool reduce_only = false;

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
            std::visit(Overloaded{
                [&](const no::ExplicitUnits& u) {
                    qty_json = real_field(u.units, "Reduce::ExplicitUnits::units");
                },
                [&](const no::OwnerOpenedUnits&) {},
                [&](const no::ScopeFraction&) {},
                [&](const auto&) {
                    throw std::runtime_error("order-events: unknown ReductionSize alternative");
                },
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
        [&](const auto&) {
            throw std::runtime_error("order-events: unknown OrderIntent alternative");
        },
    }, req.intent);

    std::string trigger_name;
    Json limit_price, stop_price, trail_offset, trail_arm_price;

    std::visit(Overloaded{
        [&](const no::Market&) {
            trigger_name = "market";
        },
        [&](const no::Limit& trigger) {
            trigger_name = "limit";
            limit_price = real_field(trigger.price, "Limit::price");
        },
        [&](const no::Stop& trigger) {
            trigger_name = "stop";
            stop_price = real_field(trigger.price, "Stop::price");
        },
        [&](const no::StopLimit& trigger) {
            trigger_name = "stop_limit";
            stop_price = real_field(trigger.stop, "StopLimit::stop");
            limit_price = real_field(trigger.limit, "StopLimit::limit");
        },
        [&](const no::Trail& trigger) {
            trigger_name = "trail";
            trail_offset = real_field(trigger.offset, "Trail::offset");
            if (trigger.arm_price) {
                trail_arm_price = real_field(*trigger.arm_price, "Trail::arm_price");
            }
        },
        [&](const auto&) {
            throw std::runtime_error("order-events: unknown Trigger alternative");
        },
    }, req.trigger);

    return Json::object({
        {"action", std::move(action_json)},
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
        const auto ws = host.native_event_window_start();
        if (ws > 1) event_cursor_ = ws - 1;
        for (const auto& m : host.native_events(event_cursor_)) {
            event_cursor_ = std::max(event_cursor_, m.ordinal);
        }
        host.native_acknowledge_events(std::numeric_limits<std::uint64_t>::max());
    }

    void drain(pineforge::NativeStrategyHost& host,
               const std::vector<PreparedFillAction>& fills,
               std::int64_t fallback_bar_index,
               const std::string& deployment,
               const std::string& strategy_name,
               const std::string& symbol,
               const std::string& timeframe,
               std::vector<Event>& out) {
        const auto market_events = host.native_events(event_cursor_);
        const std::int64_t fallback_ts = host.native_decision_floor();
        drain_events(market_events, fallback_ts, fills, fallback_bar_index,
                     deployment, strategy_name, symbol, timeframe, out);
        host.native_acknowledge_events(event_cursor_);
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

        std::size_t applied_total = 0;
        for (const auto& m : market_events) {
            if (m.kind == pineforge::NativeEventKind::Command && m.command &&
                !m.command->valueless_by_exception() &&
                std::holds_alternative<no::ExecutionAppliedEvent>(*m.command)) {
                ++applied_total;
            }
        }
        std::size_t applied_seen = 0;
        std::size_t fill_idx = 0;
        std::uint64_t next_cursor = event_cursor_;
        std::map<std::uint64_t, std::pair<std::int64_t, std::int64_t>> ordinal_coords;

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
                    emit_record("order_reject", ev.ordinal, fallback_bar_index, fallback_ts,
                                std::move(order));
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
                    emit_record("order_reject", ev.ordinal, fallback_bar_index, fallback_ts,
                                std::move(order));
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
                    if (ev.cause) {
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
                    if (!std::isfinite(ev.closed_units) || ev.closed_units < 0.0) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent has invalid closed_units");
                    }
                    if (!std::isfinite(ev.opened_units) || ev.opened_units < 0.0) {
                        throw std::runtime_error(
                            "order-events: ExecutionAppliedEvent has invalid opened_units");
                    }
                    ++applied_seen;
                    ordinal_coords[ev.ordinal] = {
                        ev.cursor.point.interval_index, ev.cursor.point.effective_time_ms};
                    double remaining_closed = ev.closed_units;
                    while (fill_idx < fills.size() && !fills[fill_idx].is_entry &&
                           remaining_closed > 1e-12) {
                        out.push_back(fills[fill_idx].event);
                        remaining_closed -= fills[fill_idx].quantity;
                        ++fill_idx;
                    }
                    const std::uint64_t expected_entry_inc =
                        ev.opened_lot_incarnation != 0 ? ev.opened_lot_incarnation : inc;
                    if (fill_idx < fills.size() && fills[fill_idx].is_entry &&
                        ev.opened_units > 0.0 &&
                        fills[fill_idx].entry_incarnation == expected_entry_inc) {
                        out.push_back(fills[fill_idx].event);
                        ++fill_idx;
                    }
                    if (applied_seen == applied_total) {
                        while (fill_idx < fills.size()) out.push_back(fills[fill_idx++].event);
                    }
                },
                [&](const no::NotWorkingEvent&) {},
                [&](const no::InvalidHandleEvent&) {},
                [&](const no::NoEffectEvent&) {},
                [&](const no::CloseBoundEvent&) {},
                [&](const no::ActivatedEvent&) {},
                [&](const no::ReservationReducedEvent&) {},
                [&](const no::DeferredGroupAdjustmentEvent&) {},
                [&](const no::QuantityBoundEvent&) {},
                [&](const no::ArmedEvent&) {},
                [&](const no::TermsResolvedEvent&) {},
                [&](const no::MarginCallEvent&) {},
                [&](const no::NativeRiskEvent&) {},
                [&](const auto&) {
                    throw std::runtime_error(
                        "order-events: unknown CommandEvent alternative at ordinal " +
                        std::to_string(m.ordinal));
                },
            }, *m.command);
        }
        while (fill_idx < fills.size()) out.push_back(fills[fill_idx++].event);
        event_cursor_ = next_cursor;
    }

private:
    std::uint64_t event_cursor_ = 0;
};

} // namespace pineforge::live
