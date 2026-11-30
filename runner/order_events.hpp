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
#include <string>
#include <type_traits>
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

template <class T, class = void>
struct has_definition : std::false_type {};
template <class T>
struct has_definition<T, std::void_t<decltype(std::declval<const T&>().definition)>>
    : std::is_convertible<decltype(std::declval<const T&>().definition),
                          pineforge::native_order::DefinitionRef> {};

template <class T, class = void>
struct has_successor_definition : std::false_type {};
template <class T>
struct has_successor_definition<
    T, std::void_t<decltype(std::declval<const T&>().successor_definition)>>
    : std::is_convertible<decltype(std::declval<const T&>().successor_definition),
                          pineforge::native_order::DefinitionRef> {};

template <class T, class = void>
struct has_birth : std::false_type {};
template <class T>
struct has_birth<T, std::void_t<decltype(std::declval<const T&>().birth)>>
    : std::is_same<std::decay_t<decltype(std::declval<const T&>().birth)>,
                   pineforge::native_order::Birth> {};

template <class T, class = void>
struct has_reason : std::false_type {};
template <class T>
struct has_reason<T, std::void_t<decltype(std::declval<const T&>().reason)>> : std::true_type {};

template <class T, class = void>
struct has_cause : std::false_type {};
template <class T>
struct has_cause<T, std::void_t<decltype(std::declval<const T&>().cause)>> : std::true_type {};

template <class T>
struct is_handle_or_opt : std::bool_constant<
    std::is_same_v<std::decay_t<T>, pineforge::native_order::RequestHandle> ||
    std::is_same_v<std::decay_t<T>, std::optional<pineforge::native_order::RequestHandle>>> {};

inline std::optional<pineforge::native_order::RequestHandle> to_opt_handle(
        const pineforge::native_order::RequestHandle& h) { return h; }
inline std::optional<pineforge::native_order::RequestHandle> to_opt_handle(
        const std::optional<pineforge::native_order::RequestHandle>& h) { return h; }

template <class T, class = void>
struct has_handle_field : std::false_type {};
template <class T>
struct has_handle_field<T, std::void_t<decltype(std::declval<const T&>().handle)>>
    : is_handle_or_opt<decltype(std::declval<const T&>().handle)> {};

template <class T, class = void>
struct has_handle_method : std::false_type {};
template <class T>
struct has_handle_method<T, std::void_t<decltype(std::declval<const T&>().handle())>>
    : is_handle_or_opt<decltype(std::declval<const T&>().handle())> {};

template <class T, class = void>
struct has_target_field : std::false_type {};
template <class T>
struct has_target_field<T, std::void_t<decltype(std::declval<const T&>().target)>>
    : is_handle_or_opt<decltype(std::declval<const T&>().target)> {};

template <class T, class = void>
struct has_recipient_field : std::false_type {};
template <class T>
struct has_recipient_field<T, std::void_t<decltype(std::declval<const T&>().recipient)>>
    : is_handle_or_opt<decltype(std::declval<const T&>().recipient)> {};

template <class T, class = void>
struct has_request_handle_field : std::false_type {};
template <class T>
struct has_request_handle_field<T, std::void_t<decltype(std::declval<const T&>().request)>>
    : is_handle_or_opt<decltype(std::declval<const T&>().request)> {};

template <class T>
struct is_request_or_opt : std::bool_constant<
    std::is_same_v<std::decay_t<T>, pineforge::native_order::Request> ||
    std::is_same_v<std::decay_t<T>, std::optional<pineforge::native_order::Request>>> {};

inline const pineforge::native_order::Request* to_req_ptr(
        const pineforge::native_order::Request& r) { return &r; }
inline const pineforge::native_order::Request* to_req_ptr(
        const std::optional<pineforge::native_order::Request>& r) { return r ? &*r : nullptr; }

template <class T, class = void>
struct has_request_field : std::false_type {};
template <class T>
struct has_request_field<T, std::void_t<decltype(std::declval<const T&>().request)>>
    : is_request_or_opt<decltype(std::declval<const T&>().request)> {};

template <class T, class = void>
struct has_attempted_field : std::false_type {};
template <class T>
struct has_attempted_field<T, std::void_t<decltype(std::declval<const T&>().attempted)>>
    : is_request_or_opt<decltype(std::declval<const T&>().attempted)> {};

template <class T, class = void>
struct has_attempted_request_field : std::false_type {};
template <class T>
struct has_attempted_request_field<
    T, std::void_t<decltype(std::declval<const T&>().attempted_request)>>
    : is_request_or_opt<decltype(std::declval<const T&>().attempted_request)> {};

template <class T, class = void>
struct has_replacement_field : std::false_type {};
template <class T>
struct has_replacement_field<T, std::void_t<decltype(std::declval<const T&>().replacement)>>
    : is_request_or_opt<decltype(std::declval<const T&>().replacement)> {};

template <class T>
struct is_cursor_or_opt : std::bool_constant<
    std::is_same_v<std::decay_t<T>, pineforge::native_order::MatchCursor> ||
    std::is_same_v<std::decay_t<T>, std::optional<pineforge::native_order::MatchCursor>>> {};

inline const pineforge::native_order::MatchCursor* to_cursor_ptr(
        const pineforge::native_order::MatchCursor& c) { return &c; }
inline const pineforge::native_order::MatchCursor* to_cursor_ptr(
        const std::optional<pineforge::native_order::MatchCursor>& c) { return c ? &*c : nullptr; }

template <class T, class = void>
struct has_cursor_field : std::false_type {};
template <class T>
struct has_cursor_field<T, std::void_t<decltype(std::declval<const T&>().cursor)>>
    : is_cursor_or_opt<decltype(std::declval<const T&>().cursor)> {};

template <class T, class = void>
struct has_decision_time_ms : std::false_type {};
template <class T>
struct has_decision_time_ms<T, std::void_t<decltype(std::declval<const T&>().decision_time_ms)>>
    : std::is_integral<std::decay_t<decltype(std::declval<const T&>().decision_time_ms)>> {};

template <class T>
pineforge::native_order::DefinitionRef extract_definition(const T& ev) {
    (void)ev;
    if constexpr (has_definition<T>::value) {
        return ev.definition;
    } else if constexpr (has_successor_definition<T>::value) {
        return ev.successor_definition;
    } else {
        return nullptr;
    }
}

template <class T>
std::optional<pineforge::native_order::RequestHandle> extract_handle(const T& ev) {
    (void)ev;
    if constexpr (has_definition<T>::value) {
        if (ev.definition) return ev.definition->handle;
    }
    if constexpr (has_successor_definition<T>::value) {
        if (ev.successor_definition) return ev.successor_definition->handle;
    }
    if constexpr (has_handle_method<T>::value) {
        return to_opt_handle(ev.handle());
    } else if constexpr (has_handle_field<T>::value) {
        return to_opt_handle(ev.handle);
    } else if constexpr (has_target_field<T>::value) {
        return to_opt_handle(ev.target);
    } else if constexpr (has_recipient_field<T>::value) {
        return to_opt_handle(ev.recipient);
    } else if constexpr (has_request_handle_field<T>::value) {
        return to_opt_handle(ev.request);
    }
    return std::nullopt;
}

template <class T>
const pineforge::native_order::Request* extract_request(const T& ev) {
    (void)ev;
    if constexpr (has_request_field<T>::value) {
        if (const auto* r = to_req_ptr(ev.request)) return r;
    }
    if constexpr (has_attempted_field<T>::value) {
        if (const auto* r = to_req_ptr(ev.attempted)) return r;
    }
    if constexpr (has_attempted_request_field<T>::value) {
        if (const auto* r = to_req_ptr(ev.attempted_request)) return r;
    }
    if constexpr (has_replacement_field<T>::value) {
        if (const auto* r = to_req_ptr(ev.replacement)) return r;
    }
    if constexpr (has_definition<T>::value) {
        if (ev.definition) return &ev.definition->request;
    }
    if constexpr (has_successor_definition<T>::value) {
        if (ev.successor_definition) return &ev.successor_definition->request;
    }
    return nullptr;
}

template <class T>
const pineforge::native_order::MatchCursor* extract_cursor(const T& ev) {
    (void)ev;
    if constexpr (has_cursor_field<T>::value) {
        return to_cursor_ptr(ev.cursor);
    } else {
        return nullptr;
    }
}

inline Json finite_real_or_null(double value) {
    if (!std::isfinite(value)) return Json{};
    if (value == 0.0) value = 0.0;
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setprecision(17) << value;
    return Json::number(s.str());
}

inline std::string match_reject_reason_name(pineforge::native_order::MatchRejectReason reason) {
    using R = pineforge::native_order::MatchRejectReason;
    switch (reason) {
    case R::RiskLimit: return "risk_limit";
    case R::OpeningDirection: return "opening_direction";
    case R::MaxAbsUnits: return "max_abs_units";
    case R::MaxOpenLots: return "max_open_lots";
    case R::InitialMargin: return "initial_margin";
    case R::InvalidTerms: return "invalid_terms";
    case R::TermsUnresolved: return "terms_unresolved";
    case R::NoOppositeExposure: return "no_opposite_exposure";
    case R::NonpositivePrice: return "nonpositive_price";
    case R::UnrepresentableQuantity: return "unrepresentable_quantity";
    case R::HostPrecommit: return "host_precommit";
    default: return "code_" + std::to_string(static_cast<std::uint64_t>(reason));
    }
}

inline std::string cancel_reason_name(pineforge::native_order::CancelReason reason, bool has_cause) {
    using R = pineforge::native_order::CancelReason;
    switch (reason) {
    case R::Superseded: return "superseded";
    case R::Group: return "group";
    default: return has_cause ? "cascade" : "cancelled";
    }
}

inline Json order_terms_json(std::uint64_t incarnation,
                             const pineforge::native_order::Request* req) {
    std::string intent_name = "unknown";
    Json action_json;
    Json qty_json;
    bool reduce_only = false;
    std::string trigger_name = "unknown";
    Json limit_price, stop_price, trail_offset, trail_arm_price;
    if (req) {
        std::visit([&](const auto& intent) {
            (void)intent;
            using I = std::decay_t<decltype(intent)>;
            if constexpr (std::is_same_v<I, pineforge::native_order::Flatten>) {
                intent_name = "flatten";
                reduce_only = true;
            } else if constexpr (std::is_same_v<I, pineforge::native_order::Reduce>) {
                intent_name = "reduce";
                reduce_only = true;
                if (const auto* u = std::get_if<pineforge::native_order::ExplicitUnits>(&intent.size))
                    qty_json = finite_real_or_null(u->units);
            } else if constexpr (std::is_same_v<I, pineforge::native_order::Transact>) {
                intent_name = "transact";
                if (std::isfinite(intent.signed_units) && intent.signed_units != 0.0) {
                    action_json = Json::string(intent.signed_units > 0.0 ? "buy" : "sell");
                    qty_json = finite_real_or_null(std::abs(intent.signed_units));
                } else {
                    qty_json = finite_real_or_null(intent.signed_units);
                }
            } else if constexpr (std::is_same_v<I, pineforge::native_order::ReverseTo>) {
                intent_name = "reverse_to";
                if (std::isfinite(intent.signed_units) && intent.signed_units != 0.0) {
                    action_json = Json::string(intent.signed_units > 0.0 ? "buy" : "sell");
                    qty_json = finite_real_or_null(std::abs(intent.signed_units));
                } else {
                    qty_json = finite_real_or_null(intent.signed_units);
                }
            } else if constexpr (std::is_same_v<I, pineforge::native_order::HostSized>) {
                reduce_only = intent.kind == pineforge::native_order::HostSizedKind::Close;
                intent_name = reduce_only ? "host_sized_close" : "host_sized_open";
                if (intent.side)
                    action_json = Json::string(*intent.side == pineforge::native_order::Side::Long ? "buy" : "sell");
            } else if constexpr (std::is_same_v<I, pineforge::native_order::Sized>) {
                intent_name = "sized";
                action_json = Json::string(intent.side == pineforge::native_order::Side::Long ? "buy" : "sell");
            }
        }, req->intent);
        std::visit([&](const auto& trigger) {
            (void)trigger;
            using Tr = std::decay_t<decltype(trigger)>;
            if constexpr (std::is_same_v<Tr, pineforge::native_order::Market>) {
                trigger_name = "market";
            } else if constexpr (std::is_same_v<Tr, pineforge::native_order::Limit>) {
                trigger_name = "limit";
                limit_price = finite_real_or_null(trigger.price);
            } else if constexpr (std::is_same_v<Tr, pineforge::native_order::Stop>) {
                trigger_name = "stop";
                stop_price = finite_real_or_null(trigger.price);
            } else if constexpr (std::is_same_v<Tr, pineforge::native_order::StopLimit>) {
                trigger_name = "stop_limit";
                stop_price = finite_real_or_null(trigger.stop);
                limit_price = finite_real_or_null(trigger.limit);
            } else if constexpr (std::is_same_v<Tr, pineforge::native_order::Trail>) {
                trigger_name = "trail";
                trail_offset = finite_real_or_null(trigger.offset);
                if (trigger.arm_price) trail_arm_price = finite_real_or_null(*trigger.arm_price);
            }
        }, req->trigger);
    }
    return Json::object({
        {"action", std::move(action_json)},
        {"comment", Json::string(req ? req->comment : "")},
        {"id", Json::string(req ? req->label : "")},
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
        definitions_.clear();
        requests_.clear();
        for (const auto& row : host.native_working_requests()) {
            if (row.definition)
                definitions_[row.definition->handle.incarnation] = row.definition;
        }
        event_cursor_ = 0;
        const auto ws = host.native_event_window_start();
        if (ws > 1) event_cursor_ = ws - 1;
        for (const auto& m : host.native_events(event_cursor_)) {
            event_cursor_ = std::max(event_cursor_, m.ordinal);
            if (m.kind == pineforge::NativeEventKind::Command && m.command)
                cache_command_definition(*m.command);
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
        using namespace detail_order_events;
        const auto market_events = host.native_events(event_cursor_);
        const std::int64_t fallback_ts = host.native_decision_floor();
        std::size_t applied_total = 0;
        for (const auto& m : market_events) {
            if (m.kind == pineforge::NativeEventKind::Command && m.command &&
                std::holds_alternative<pineforge::native_order::ExecutionAppliedEvent>(*m.command)) {
                ++applied_total;
            }
        }
        std::size_t applied_seen = 0;
        std::size_t fill_idx = 0;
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
            event_cursor_ = std::max(event_cursor_, m.ordinal);
            if (m.kind != pineforge::NativeEventKind::Command || !m.command) continue;
            std::visit([&](const auto& ev) {
                using T = std::decay_t<decltype(ev)>;
                if constexpr (std::is_same_v<T, pineforge::native_order::ExecutionAppliedEvent>) {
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
                    if (fill_idx < fills.size() && fills[fill_idx].is_entry &&
                        fills[fill_idx].entry_incarnation == ev.handle().incarnation) {
                        out.push_back(fills[fill_idx].event);
                        ++fill_idx;
                    }
                    if (applied_seen == applied_total) {
                        while (fill_idx < fills.size()) out.push_back(fills[fill_idx++].event);
                    }
                    if (ev.terminal) {
                        definitions_.erase(ev.handle().incarnation);
                        requests_.erase(ev.handle().incarnation);
                    }
                } else if constexpr (std::is_same_v<T, pineforge::native_order::ReplacedEvent>) {
                    const auto def = ev.successor_definition;
                    const std::uint64_t inc = def ? def->handle.incarnation : 0;
                    const std::uint64_t pred =
                        def && def->predecessor ? def->predecessor->incarnation : inc;
                    if (!ev.kept_handle() && pred != 0 && pred != inc) {
                        definitions_.erase(pred);
                        requests_.erase(pred);
                    }
                    if (def && inc != 0) definitions_[inc] = def;
                    const std::int64_t ts = def ? def->birth.decision_time_lower_bound : fallback_ts;
                    const std::int64_t bar = fallback_bar_index;
                    auto order = order_terms_json(inc, def ? &def->request : nullptr);
                    order.members["kept_handle"] = Json::boolean(ev.kept_handle());
                    order.members["predecessor_incarnation"] = Json::number(std::to_string(pred));
                    emit_record("order_replace", ev.ordinal, bar, ts, std::move(order));
                } else if constexpr (std::is_same_v<T, pineforge::native_order::CancelledEvent>) {
                    const auto def = extract_definition(ev);
                    const auto handle = extract_handle(ev);
                    const std::uint64_t inc = handle ? handle->incarnation : 0;
                    const pineforge::native_order::Request* req = lookup_request(ev, def, inc);
                    std::int64_t bar = fallback_bar_index;
                    std::int64_t ts = fallback_ts;
                    if (const auto* cur = extract_cursor(ev)) {
                        bar = cur->point.interval_index;
                        ts = cur->point.effective_time_ms;
                    } else if (ev.cause) {
                        const auto found = ordinal_coords.find(ev.cause->ordinal);
                        if (found != ordinal_coords.end()) {
                            bar = found->second.first;
                            ts = found->second.second;
                        }
                    }
                    auto order = order_terms_json(inc, req);
                    order.members["cause_ordinal"] = ev.cause
                        ? Json::number(std::to_string(ev.cause->ordinal)) : Json{};
                    order.members["reason"] = Json::string(
                        cancel_reason_name(ev.reason, ev.cause.has_value()));
                    order.members["reason_code"] = Json::number(
                        std::to_string(static_cast<std::uint64_t>(ev.reason)));
                    emit_record("order_cancel", ev.ordinal, bar, ts, std::move(order));
                    if (inc != 0) {
                        definitions_.erase(inc);
                        requests_.erase(inc);
                    }
                } else if constexpr (std::is_same_v<T, pineforge::native_order::RejectedEvent> ||
                                     std::is_same_v<T, pineforge::native_order::ReplaceRejectedEvent> ||
                                     std::is_same_v<T, pineforge::native_order::MatchRejectedEvent>) {
                    const auto def = extract_definition(ev);
                    const auto handle = extract_handle(ev);
                    const std::uint64_t inc = handle ? handle->incarnation : 0;
                    const pineforge::native_order::Request* req = lookup_request(ev, def, inc);
                    std::int64_t bar = fallback_bar_index;
                    std::int64_t ts = fallback_ts;
                    if (const auto* cur = extract_cursor(ev)) {
                        bar = cur->point.interval_index;
                        ts = cur->point.effective_time_ms;
                    } else if constexpr (has_decision_time_ms<T>::value) {
                        ts = static_cast<std::int64_t>(ev.decision_time_ms);
                    }
                    const auto code = static_cast<std::uint64_t>(ev.reason);
                    std::string stage = "submit";
                    std::string reason_text = "code_" + std::to_string(code);
                    if constexpr (std::is_same_v<T, pineforge::native_order::ReplaceRejectedEvent>) {
                        stage = "replace";
                    } else if constexpr (std::is_same_v<T, pineforge::native_order::MatchRejectedEvent>) {
                        stage = "match";
                        reason_text = match_reject_reason_name(ev.reason);
                    }
                    auto order = order_terms_json(inc, req);
                    order.members["reason"] = Json::string(reason_text);
                    order.members["reason_code"] = Json::number(std::to_string(code));
                    order.members["reject_stage"] = Json::string(stage);
                    emit_record("order_reject", ev.ordinal, bar, ts, std::move(order));
                    if constexpr (std::is_same_v<T, pineforge::native_order::MatchRejectedEvent>) {
                        if (inc != 0) {
                            definitions_.erase(inc);
                            requests_.erase(inc);
                        }
                    }
                } else if constexpr (std::is_same_v<T, pineforge::native_order::ActivatedEvent> ||
                                     std::is_same_v<T, pineforge::native_order::NativeRiskEvent> ||
                                     std::is_same_v<T, pineforge::native_order::NoEffectEvent> ||
                                     std::is_same_v<T, pineforge::native_order::MarginCallEvent>) {
                    (void)ev;
                } else {
                    bool is_create = false;
                    const auto def = extract_definition(ev);
                    if constexpr (has_definition<T>::value) {
                        is_create = def && def->birth.acceptance_ordinal == ev.ordinal &&
                                    !def->predecessor.has_value();
                    } else if constexpr (has_birth<T>::value) {
                        is_create = ev.birth.acceptance_ordinal == ev.ordinal;
                    } else if constexpr ((has_handle_field<T>::value || has_handle_method<T>::value ||
                                          has_target_field<T>::value) &&
                                         has_request_field<T>::value &&
                                         !has_reason<T>::value && !has_cause<T>::value) {
                        is_create = true;
                    }
                    if (is_create) {
                        const auto handle = extract_handle(ev);
                        const std::uint64_t inc = handle ? handle->incarnation : 0;
                        const pineforge::native_order::Request* req = extract_request(ev);
                        if (def && inc != 0) definitions_[inc] = def;
                        else if (req && inc != 0) requests_[inc] = *req;
                        std::int64_t bar = fallback_bar_index;
                        std::int64_t ts = fallback_ts;
                        if (def) {
                            ts = def->birth.decision_time_lower_bound;
                        } else if constexpr (has_birth<T>::value) {
                            ts = ev.birth.decision_time_lower_bound;
                        } else if constexpr (has_decision_time_ms<T>::value) {
                            ts = static_cast<std::int64_t>(ev.decision_time_ms);
                        }
                        emit_record("order_create", ev.ordinal, bar, ts, order_terms_json(inc, req));
                    }
                }
            }, *m.command);
        }
        while (fill_idx < fills.size()) out.push_back(fills[fill_idx++].event);
        host.native_acknowledge_events(event_cursor_);
    }

private:
    template <class T>
    const pineforge::native_order::Request* lookup_request(
            const T& ev, const pineforge::native_order::DefinitionRef& def,
            std::uint64_t inc) const {
        if (const auto* r = detail_order_events::extract_request(ev)) return r;
        if (def) return &def->request;
        if (inc != 0) {
            if (const auto it = definitions_.find(inc); it != definitions_.end() && it->second)
                return &it->second->request;
            if (const auto it = requests_.find(inc); it != requests_.end())
                return &it->second;
        }
        return nullptr;
    }

    void cache_command_definition(const pineforge::native_order::CommandEvent& cmd) {
        using namespace detail_order_events;
        std::visit([&](const auto& ev) {
            const auto def = extract_definition(ev);
            const auto handle = extract_handle(ev);
            const std::uint64_t inc = handle ? handle->incarnation : 0;
            if (def && inc != 0) definitions_[inc] = def;
            else if (const auto* r = extract_request(ev); r && inc != 0) requests_[inc] = *r;
        }, cmd);
    }

    std::uint64_t event_cursor_ = 0;
    std::map<std::uint64_t, pineforge::native_order::DefinitionRef> definitions_;
    std::map<std::uint64_t, pineforge::native_order::Request> requests_;
};

} // namespace pineforge::live
