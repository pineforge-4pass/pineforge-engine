// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <pineforge/native_host.hpp>
#include "../runner/json.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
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

namespace pineforge::live::replay_observer {

inline Json json_real(double value) {
    if (!std::isfinite(value))
        throw std::runtime_error("nonfinite replay fill number");
    if (value == 0.0) value = 0.0;
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << std::setprecision(17) << value;
    return Json::number(text.str());
}

inline Json json_i64(std::int64_t value) {
    return Json::number(std::to_string(value));
}

inline Json json_u64(std::uint64_t value) {
    return Json::number(std::to_string(value));
}

inline Json fill_record(int origin_input_index, std::int64_t timestamp, int bar_index,
                        bool is_entry, bool is_long, double contracts, double price,
                        const std::string& id, const std::string& comment,
                        std::uint64_t entry_incarnation) {
    return Json::object({
        {"origin_input_index", json_i64(origin_input_index)},
        {"timestamp", json_i64(timestamp)},
        {"bar_index", json_i64(bar_index)},
        {"order", Json::object({
            {"id", Json::string(id)},
            {"comment", Json::string(comment)},
            {"action", Json::string((is_entry ? is_long : !is_long) ? "buy" : "sell")},
            {"leg", Json::string(is_entry ? "entry" : "exit")},
            {"contracts", json_real(contracts)},
            {"price", json_real(price)},
            {"reduce_only", Json::boolean(!is_entry)},
            {"entry_incarnation", json_u64(entry_incarnation)},
        })},
    });
}

inline int export_fills(void* state, const char* path) {
    try {
        if (!state || !path) return -1;
        auto* host = dynamic_cast<pineforge::NativeStrategyHost*>(
            static_cast<pineforge::BacktestEngine*>(state));
        if (!host) return -1;
        std::ofstream output(path);
        if (!output) return -1;
        const auto lots = host->native_open_lots(std::numeric_limits<double>::quiet_NaN());
        const std::size_t closed_total = host->closed_trade_count();
        for (const auto& event : host->native_events(0)) {
            if (!event.command) continue;
            const auto* applied =
                std::get_if<pineforge::native_order::ExecutionAppliedEvent>(&*event.command);
            if (!applied) continue;
            const int origin = applied->cursor.point.input_interval_index;
            if (applied->first_trade_index > closed_total ||
                applied->closed_trade_count > closed_total - applied->first_trade_index)
                throw std::runtime_error("closed trade range out of bounds");
            for (std::size_t k = 0; k < applied->closed_trade_count; ++k) {
                // The fill names the order; the displayed trade supplies the comment.
                const auto& trade = host->materialize_report_trade(
                    static_cast<int>(applied->first_trade_index + k));
                output << fill_record(origin, trade.exit_time, trade.exit_bar_index, false,
                                      trade.is_long, trade.qty, trade.exit_price,
                                      applied->request().label, trade.exit_comment,
                                      trade.entry_incarnation).dump()
                       << '\n';
            }
            if (!applied->opened_lot_incarnation) continue;
            bool found = false;
            for (const auto& lot : lots) {
                if (lot.entry_incarnation != applied->opened_lot_incarnation) continue;
                output << fill_record(origin, lot.entry_time_ms, lot.entry_bar_index, true,
                                      lot.signed_units > 0.0, std::abs(applied->opened_units),
                                      lot.entry_price, lot.entry_label, lot.entry_comment,
                                      lot.entry_incarnation).dump()
                       << '\n';
                found = true;
                break;
            }
            if (found) continue;
            for (std::size_t index = 0; index < closed_total; ++index) {
                const auto trade = host->closed_trade(index);
                if (trade.entry_incarnation != applied->opened_lot_incarnation) continue;
                output << fill_record(origin, trade.entry_time, trade.entry_bar_index, true,
                                      trade.is_long, std::abs(applied->opened_units),
                                      trade.entry_price, trade.entry_id, trade.entry_comment,
                                      trade.entry_incarnation).dump()
                       << '\n';
                found = true;
                break;
            }
            if (!found) throw std::runtime_error("opening lot metadata unavailable");
        }
        return output ? 0 : -1;
    } catch (...) {
        return -1;
    }
}

struct OrderEventStep {
    std::uint64_t min_ordinal = 0;
    std::uint64_t max_ordinal = 0;
    std::int64_t step_bar = 0;
    std::int64_t decision_floor = 0;
};

inline int step_snapshot(void* state, std::uint64_t* last_ordinal,
                         std::int64_t* step_bar, std::int64_t* decision_floor) {
    try {
        if (!state || !last_ordinal || !step_bar || !decision_floor) return -1;
        auto* engine = dynamic_cast<pineforge::NativeStrategyHost*>(
            static_cast<pineforge::BacktestEngine*>(state));
        if (!engine) return -1;
        const auto ws = engine->native_event_window_start();
        std::uint64_t hi = (ws > 1) ? (ws - 1) : 0;
        const std::uint64_t after = (*last_ordinal > hi) ? *last_ordinal : hi;
        for (const auto& ev : engine->native_events(after)) {
            if (ev.ordinal > hi) hi = ev.ordinal;
        }
        if (hi > *last_ordinal) *last_ordinal = hi;
        const std::int64_t bars_done = engine->script_bars_processed();
        *step_bar = (bars_done > 0) ? (bars_done - 1) : 0;
        *decision_floor = engine->native_decision_floor();
        return 0;
    } catch (...) {
        return -1;
    }
}

namespace order_event_detail {

inline Json finite_real_or_null(double value) {
    if (!std::isfinite(value)) return Json{};
    return json_real(value);
}

inline std::string map_request_reject(pineforge::native_order::RequestRejectReason reason) {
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
    throw std::runtime_error("unknown request reject reason");
}

inline std::string map_match_reject(pineforge::native_order::MatchRejectReason reason) {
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
    throw std::runtime_error("unknown match reject reason");
}

inline std::string map_cancel_reason(pineforge::native_order::CancelReason reason) {
    using R = pineforge::native_order::CancelReason;
    switch (reason) {
    case R::User: return "user";
    case R::Group: return "group";
    case R::OwnerGone: return "owner_gone";
    case R::UnsupportedRelation: return "unsupported_relation";
    case R::Superseded: return "superseded";
    }
    throw std::runtime_error("unknown cancel reason");
}

inline std::string map_side(pineforge::native_order::Side side) {
    using S = pineforge::native_order::Side;
    switch (side) {
    case S::Long: return "buy";
    case S::Short: return "sell";
    }
    throw std::runtime_error("unknown side");
}

inline std::string map_rounding(pineforge::native_order::NativeAnchorRounding rounding) {
    using R = pineforge::native_order::NativeAnchorRounding;
    switch (rounding) {
    case R::Raw: return "raw";
    case R::HalfUp: return "half_up";
    case R::Directional: return "directional";
    }
    throw std::runtime_error("unknown anchor rounding");
}

inline Json build_order_terms(std::uint64_t incarnation,
                              const pineforge::native_order::Request& req,
                              bool strict) {
    namespace no = pineforge::native_order;
    const auto real_val = [&](double v) { return strict ? json_real(v) : finite_real_or_null(v); };

    std::string intent_name;
    Json action_json;
    Json qty_json;
    bool reduce_only = false;

    if (std::holds_alternative<no::Flatten>(req.intent)) {
        intent_name = "flatten";
        reduce_only = true;
    } else if (const auto* red = std::get_if<no::Reduce>(&req.intent)) {
        intent_name = "reduce";
        reduce_only = true;
        if (const auto* u = std::get_if<no::ExplicitUnits>(&red->size)) {
            qty_json = real_val(u->units);
        }
    } else if (const auto* tx = std::get_if<no::Transact>(&req.intent)) {
        intent_name = "transact";
        if (std::isfinite(tx->signed_units) && tx->signed_units != 0.0) {
            action_json = Json::string(tx->signed_units > 0.0 ? "buy" : "sell");
            qty_json = finite_real_or_null(std::abs(tx->signed_units));
        } else if (strict) {
            throw std::runtime_error("transact has zero or nonfinite units");
        } else {
            qty_json = finite_real_or_null(tx->signed_units);
        }
    } else if (const auto* rev = std::get_if<no::ReverseTo>(&req.intent)) {
        intent_name = "reverse_to";
        if (std::isfinite(rev->signed_units) && rev->signed_units != 0.0) {
            action_json = Json::string(rev->signed_units > 0.0 ? "buy" : "sell");
            qty_json = finite_real_or_null(std::abs(rev->signed_units));
        } else if (strict && !std::isfinite(rev->signed_units)) {
            throw std::runtime_error("reverse_to has nonfinite units");
        } else {
            qty_json = finite_real_or_null(rev->signed_units);
        }
    } else if (const auto* hs = std::get_if<no::HostSized>(&req.intent)) {
        reduce_only = (hs->kind == no::HostSizedKind::Close);
        intent_name = reduce_only ? "host_sized_close" : "host_sized_open";
        if (hs->side) {
            action_json = Json::string(map_side(*hs->side));
        } else if (strict && !reduce_only) {
            throw std::runtime_error("host_sized_open missing side");
        }
    } else if (const auto* sz = std::get_if<no::Sized>(&req.intent)) {
        intent_name = "sized";
        action_json = Json::string(map_side(sz->side));
    } else {
        throw std::runtime_error("unrecognized order intent");
    }

    bool anchored = false;
    Json anchor_json;
    if (const auto* anc = std::get_if<no::FromOwnerFill>(&req.anchor)) {
        anchored = true;
        Json owner_inc_json;
        if (const auto* wait = std::get_if<no::WaitForApplied>(&req.owner)) {
            if (wait->parent.incarnation != 0) {
                owner_inc_json = json_u64(wait->parent.incarnation);
            } else if (strict) {
                throw std::runtime_error("anchored request has zero owner incarnation");
            }
        } else if (strict) {
            throw std::runtime_error("anchored request requires WaitForApplied owner");
        }
        anchor_json = Json::object({
            {"kind", Json::string("from_owner_fill")},
            {"offset", real_val(anc->offset)},
            {"owner_incarnation", std::move(owner_inc_json)},
            {"rounding", Json::string(map_rounding(anc->rounding))},
            {"ticks", Json::boolean(anc->ticks)},
        });
    }

    std::string trigger_name;
    Json limit_price, stop_price, trail_offset, trail_arm_price;
    if (std::holds_alternative<no::Market>(req.trigger)) {
        if (anchored && strict) throw std::runtime_error("anchored market trigger");
        trigger_name = "market";
    } else if (const auto* lim = std::get_if<no::Limit>(&req.trigger)) {
        trigger_name = "limit";
        if (anchored) {
            if (lim->price == 0.0) limit_price = Json{};
            else if (strict) throw std::runtime_error("anchored limit has nonzero price");
            else limit_price = finite_real_or_null(lim->price);
        } else {
            limit_price = real_val(lim->price);
        }
    } else if (const auto* stp = std::get_if<no::Stop>(&req.trigger)) {
        trigger_name = "stop";
        if (anchored) {
            if (stp->price == 0.0) stop_price = Json{};
            else if (strict) throw std::runtime_error("anchored stop has nonzero price");
            else stop_price = finite_real_or_null(stp->price);
        } else {
            stop_price = real_val(stp->price);
        }
    } else if (const auto* sl = std::get_if<no::StopLimit>(&req.trigger)) {
        if (anchored && strict) throw std::runtime_error("anchored stop_limit trigger");
        trigger_name = "stop_limit";
        stop_price = real_val(sl->stop);
        limit_price = real_val(sl->limit);
    } else if (const auto* tr = std::get_if<no::Trail>(&req.trigger)) {
        trigger_name = "trail";
        trail_offset = real_val(tr->offset);
        if (anchored) {
            if (!tr->arm_price || *tr->arm_price == 0.0) trail_arm_price = Json{};
            else if (strict) throw std::runtime_error("anchored trail has nonzero arm_price");
            else trail_arm_price = finite_real_or_null(*tr->arm_price);
        } else if (tr->arm_price) {
            trail_arm_price = real_val(*tr->arm_price);
        }
    } else {
        throw std::runtime_error("unrecognized order trigger");
    }

    return Json::object({
        {"action", std::move(action_json)},
        {"anchor", std::move(anchor_json)},
        {"comment", Json::string(req.comment)},
        {"id", Json::string(req.label)},
        {"incarnation", json_u64(incarnation)},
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

}  // namespace order_event_detail

inline int export_order_events(void* state, const char* path,
                               const OrderEventStep* steps = nullptr,
                               std::size_t step_count = 0,
                               bool use_steps = false) {
    try {
        if (!state || !path) return -1;
        if (use_steps && step_count > 0 && !steps) return -1;
        auto* engine = dynamic_cast<pineforge::NativeStrategyHost*>(
            static_cast<pineforge::BacktestEngine*>(state));
        if (!engine) return -1;
        std::ofstream output(path);
        if (!output) return -1;

        namespace no = pineforge::native_order;
        using namespace order_event_detail;

        const bool has_steps = use_steps;
        std::size_t step_idx = 0;
        std::map<std::uint64_t, std::pair<std::int64_t, std::int64_t>> ordinal_coords;
        std::map<std::uint64_t, double> bound_quantities;

        const auto write_row = [&](const char* kind, std::uint64_t ordinal,
                                   std::optional<std::int64_t> bar_index,
                                   std::optional<std::int64_t> timestamp_ms,
                                   bool step_bar, bool step_ts, Json order_obj) {
            Json row = Json::object({
                {"bar_index", bar_index ? json_i64(*bar_index) : Json{}},
                {"event", Json::string(kind)},
                {"kernel_ordinal", json_u64(ordinal)},
                {"order", std::move(order_obj)},
                {"step_sourced_bar", Json::boolean(step_bar)},
                {"step_sourced_timestamp", Json::boolean(step_ts)},
                {"timestamp", timestamp_ms ? json_i64(*timestamp_ms) : Json{}},
            });
            output << row.dump() << '\n';
        };

        for (const auto& market_event : engine->native_events(0)) {
            if (market_event.kind != pineforge::NativeEventKind::Command ||
                !market_event.command) {
                continue;
            }
            const OrderEventStep* cur_step = nullptr;
            if (has_steps) {
                while (step_idx < step_count &&
                       market_event.ordinal > steps[step_idx].max_ordinal) {
                    ++step_idx;
                    ordinal_coords.clear();
                    bound_quantities.clear();
                }
                if (step_idx >= step_count ||
                    market_event.ordinal < steps[step_idx].min_ordinal) {
                    continue;
                }
                cur_step = &steps[step_idx];
            }

            const auto& cmd = *market_event.command;
            if (const auto* ev = std::get_if<no::ExecutionAppliedEvent>(&cmd)) {
                ordinal_coords[ev->ordinal] = {
                    ev->cursor.point.interval_index, ev->cursor.point.effective_time_ms};
            } else if (const auto* ev = std::get_if<no::AcceptedEvent>(&cmd)) {
                if (!ev->definition) throw std::runtime_error("AcceptedEvent missing definition");
                const std::optional<std::int64_t> bar =
                    cur_step ? std::optional<std::int64_t>(cur_step->step_bar) : std::nullopt;
                write_row("order_create", ev->ordinal, bar,
                          ev->definition->birth.decision_time_lower_bound, true, false,
                          build_order_terms(ev->definition->handle.incarnation,
                                            ev->definition->request, true));
            } else if (const auto* ev = std::get_if<no::ReplacedEvent>(&cmd)) {
                if (!ev->predecessor_definition || !ev->successor_definition) {
                    throw std::runtime_error("ReplacedEvent missing definition");
                }
                const std::optional<std::int64_t> bar =
                    cur_step ? std::optional<std::int64_t>(cur_step->step_bar) : std::nullopt;
                Json order = build_order_terms(ev->successor_definition->handle.incarnation,
                                               ev->successor_definition->request, true);
                order.members["kept_handle"] = Json::boolean(ev->kept_handle());
                order.members["predecessor_incarnation"] =
                    json_u64(ev->predecessor_definition->handle.incarnation);
                write_row("order_replace", ev->ordinal, bar,
                          ev->successor_definition->birth.decision_time_lower_bound, true, false,
                          std::move(order));
            } else if (const auto* ev = std::get_if<no::RejectedEvent>(&cmd)) {
                Json order = build_order_terms(0, ev->request, false);
                order.members["reason"] = Json::string(map_request_reject(ev->reason));
                order.members["reason_code"] = json_u64(static_cast<std::uint64_t>(ev->reason));
                order.members["reject_stage"] = Json::string("submit");
                if (ev->decision_bar_index >= 0) {
                    write_row("order_reject", ev->ordinal,
                              static_cast<std::int64_t>(ev->decision_bar_index),
                              ev->decision_time_ms, false, false, std::move(order));
                } else {
                    const std::optional<std::int64_t> bar =
                        cur_step ? std::optional<std::int64_t>(cur_step->step_bar) : std::nullopt;
                    const std::optional<std::int64_t> ts =
                        cur_step ? std::optional<std::int64_t>(cur_step->decision_floor)
                                 : std::nullopt;
                    write_row("order_reject", ev->ordinal, bar, ts, true, true, std::move(order));
                }
            } else if (const auto* ev = std::get_if<no::ReplaceRejectedEvent>(&cmd)) {
                if (!ev->live_definition) {
                    throw std::runtime_error("ReplaceRejectedEvent missing live_definition");
                }
                Json order =
                    build_order_terms(ev->live_definition->handle.incarnation, ev->attempted, false);
                order.members["reason"] = Json::string(map_request_reject(ev->reason));
                order.members["reason_code"] = json_u64(static_cast<std::uint64_t>(ev->reason));
                order.members["reject_stage"] = Json::string("replace");
                if (ev->decision_bar_index >= 0) {
                    write_row("order_reject", ev->ordinal,
                              static_cast<std::int64_t>(ev->decision_bar_index),
                              ev->decision_time_ms, false, false, std::move(order));
                } else {
                    const std::optional<std::int64_t> bar =
                        cur_step ? std::optional<std::int64_t>(cur_step->step_bar) : std::nullopt;
                    const std::optional<std::int64_t> ts =
                        cur_step ? std::optional<std::int64_t>(cur_step->decision_floor)
                                 : std::nullopt;
                    write_row("order_reject", ev->ordinal, bar, ts, true, true, std::move(order));
                }
            } else if (const auto* ev = std::get_if<no::CancelledEvent>(&cmd)) {
                if (!ev->definition) throw std::runtime_error("CancelledEvent missing definition");
                std::optional<std::int64_t> bar;
                std::optional<std::int64_t> ts;
                bool step_sourced = false;
                if (ev->decision_bar_index >= 0) {
                    bar = static_cast<std::int64_t>(ev->decision_bar_index);
                    ts = ev->decision_time_ms;
                } else if (ev->cause) {
                    const auto it = ordinal_coords.find(ev->cause->ordinal);
                    if (it != ordinal_coords.end()) {
                        bar = it->second.first;
                        ts = it->second.second;
                    } else {
                        step_sourced = true;
                        if (cur_step) {
                            bar = cur_step->step_bar;
                            ts = cur_step->decision_floor;
                        }
                    }
                } else {
                    step_sourced = true;
                    if (cur_step) {
                        bar = cur_step->step_bar;
                        ts = cur_step->decision_floor;
                    }
                }
                Json order = build_order_terms(ev->definition->handle.incarnation,
                                               ev->definition->request, true);
                order.members["cause_ordinal"] =
                    ev->cause ? json_u64(ev->cause->ordinal) : Json{};
                order.members["reason"] = Json::string(map_cancel_reason(ev->reason));
                order.members["reason_code"] = json_u64(static_cast<std::uint64_t>(ev->reason));
                write_row("order_cancel", ev->ordinal, bar, ts, step_sourced, step_sourced,
                          std::move(order));
            } else if (const auto* ev = std::get_if<no::MatchRejectedEvent>(&cmd)) {
                if (!ev->definition) {
                    throw std::runtime_error("MatchRejectedEvent missing definition");
                }
                Json order = build_order_terms(ev->definition->handle.incarnation,
                                               ev->definition->request, true);
                order.members["reason"] = Json::string(map_match_reject(ev->reason));
                order.members["reason_code"] = json_u64(static_cast<std::uint64_t>(ev->reason));
                order.members["reject_stage"] = Json::string("match");
                write_row("order_reject", ev->ordinal, ev->cursor.point.interval_index,
                          ev->cursor.point.effective_time_ms, false, false, std::move(order));
            } else if (const auto* ev = std::get_if<no::NoEffectEvent>(&cmd)) {
                if (!ev->definition) throw std::runtime_error("NoEffectEvent missing definition");
                write_row("order_no_effect", ev->ordinal, ev->cursor.point.interval_index,
                          ev->cursor.point.effective_time_ms, false, false,
                          build_order_terms(ev->definition->handle.incarnation,
                                            ev->definition->request, true));
            } else if (const auto* ev = std::get_if<no::QuantityBoundEvent>(&cmd)) {
                if (!ev->definition) {
                    throw std::runtime_error("QuantityBoundEvent missing definition");
                }
                const auto* units = std::get_if<no::RemainingProjectionUnits>(&ev->remaining);
                if (!units) throw std::runtime_error("QuantityBoundEvent missing remaining units");
                bound_quantities[ev->ordinal] = units->q;
                std::optional<std::int64_t> bar;
                std::optional<std::int64_t> ts;
                bool step_sourced = false;
                const auto it = ordinal_coords.find(ev->source.ordinal);
                if (it != ordinal_coords.end()) {
                    bar = it->second.first;
                    ts = it->second.second;
                } else {
                    step_sourced = true;
                    if (cur_step) {
                        bar = cur_step->step_bar;
                        ts = cur_step->decision_floor;
                    }
                }
                Json order = build_order_terms(ev->definition->handle.incarnation,
                                               ev->definition->request, true);
                order.members["effective_deduction"] = json_real(ev->effective_deduction);
                order.members["pending_total"] = json_real(ev->pending_total);
                order.members["quantity"] = json_real(units->q);
                order.members["source_ordinal"] = json_u64(ev->source.ordinal);
                order.members["source_units"] = json_real(ev->source_units);
                write_row("order_quantity_bound", ev->ordinal, bar, ts, step_sourced, step_sourced,
                          std::move(order));
            } else if (const auto* ev = std::get_if<no::ArmedEvent>(&cmd)) {
                if (!ev->definition) throw std::runtime_error("ArmedEvent missing definition");
                const auto* wait = std::get_if<no::Wait>(&ev->before);
                if (!wait || wait->parent.incarnation == 0) {
                    throw std::runtime_error("ArmedEvent missing Wait parent incarnation");
                }
                std::optional<std::int64_t> bar;
                std::optional<std::int64_t> ts;
                bool step_sourced = false;
                std::uint64_t cause_ord = 0;
                if (const auto* enr = std::get_if<no::EnrollmentFromApplied>(&ev->enrollment)) {
                    cause_ord = enr->cause.ordinal;
                    bar = enr->cursor.point.interval_index;
                    ts = enr->cursor.point.effective_time_ms;
                } else if (const auto* enr =
                               std::get_if<no::EnrollmentFromCommand>(&ev->enrollment)) {
                    cause_ord = enr->accepted.ordinal;
                    step_sourced = true;
                    if (cur_step) {
                        bar = cur_step->step_bar;
                        ts = cur_step->decision_floor;
                    }
                } else {
                    throw std::runtime_error("ArmedEvent unrecognized enrollment");
                }
                Json order = build_order_terms(ev->definition->handle.incarnation,
                                               ev->definition->request, true);
                if (ev->quantity_resolution) {
                    const auto qit = bound_quantities.find(ev->quantity_resolution->ordinal);
                    if (qit == bound_quantities.end()) {
                        throw std::runtime_error("ArmedEvent missing bound quantity");
                    }
                    order.members["quantity"] = json_real(qit->second);
                    order.members["quantity_resolution_ordinal"] =
                        json_u64(ev->quantity_resolution->ordinal);
                } else {
                    order.members["quantity_resolution_ordinal"] = Json{};
                }
                order.members["cause_ordinal"] = json_u64(cause_ord);
                order.members["owner_incarnation"] = json_u64(wait->parent.incarnation);
                write_row("order_arm", ev->ordinal, bar, ts, step_sourced, step_sourced,
                          std::move(order));
            }
        }
        return output ? 0 : -1;
    } catch (...) {
        return -1;
    }
}

}  // namespace pineforge::live::replay_observer
