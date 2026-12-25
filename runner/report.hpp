#pragma once

#include "json.hpp"
#include "report_spool.hpp"
#include "ratio_report.hpp"
#include "../src/report_value_invalid.hpp"
#include "../src/live_report_patch.hpp"
#include <pineforge/pineforge.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <iomanip>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <type_traits>

namespace pineforge::live {

template<class Value> inline Json report_number(Value value) {
    if constexpr (std::is_integral_v<Value>) {
        return Json::number(std::to_string(value));
    } else {
        if (std::isnan(pineforge::report::number(value))) return Json::string("NaN");
        return Json::number(number_text(value));
    }
}

inline Json report_trade(const pf_trade_t& trade) {
    Json result = Json::object({});
#define PF_REPORT_FIELD(field) result.members[#field] = report_number(trade.field)
    PF_REPORT_FIELD(entry_time); PF_REPORT_FIELD(exit_time);
    PF_REPORT_FIELD(entry_price); PF_REPORT_FIELD(exit_price);
    PF_REPORT_FIELD(pnl); PF_REPORT_FIELD(pnl_pct); PF_REPORT_FIELD(is_long);
    PF_REPORT_FIELD(max_runup); PF_REPORT_FIELD(max_drawdown);
    PF_REPORT_FIELD(qty); PF_REPORT_FIELD(commission);
    PF_REPORT_FIELD(entry_bar_index); PF_REPORT_FIELD(exit_bar_index);
    PF_REPORT_FIELD(open_at_end); PF_REPORT_FIELD(entry_commission);
#undef PF_REPORT_FIELD
    return result;
}

// Compare each field in its declared type. Seventeen significant digits
// distinguish finite doubles, including the sign of zero. All non-finite
// values (na and both infinities) publish the same string, "NaN". If kinds
// can change, compare Json values instead: 1 and 1.0 both publish 1, while
// an incoming token spelled 1.0 is distinct from 1.
template<class T> inline bool same_report_number(T a, T b) {
    if constexpr (std::is_integral_v<T>) return a == b;
    else if (!std::isfinite(a)) return !std::isfinite(b);
    else return a == b && (a != 0 || std::signbit(a) == std::signbit(b));
}

inline Json report_stats(const pf_trade_stats_t& stats, const pf_trade_stats_t* previous = nullptr) {
    Json result = Json::object({});
#define PF_REPORT_FIELD(field) \
    if (!previous || !same_report_number(previous->field, stats.field)) \
        result.members[#field] = report_number(stats.field)
    PF_REPORT_FIELD(num_trades); PF_REPORT_FIELD(num_wins); PF_REPORT_FIELD(num_losses);
    PF_REPORT_FIELD(num_even); PF_REPORT_FIELD(percent_profitable);
    PF_REPORT_FIELD(net_profit); PF_REPORT_FIELD(net_profit_pct);
    PF_REPORT_FIELD(gross_profit); PF_REPORT_FIELD(gross_profit_pct);
    PF_REPORT_FIELD(gross_loss); PF_REPORT_FIELD(gross_loss_pct);
    PF_REPORT_FIELD(profit_factor); PF_REPORT_FIELD(avg_trade); PF_REPORT_FIELD(avg_trade_pct);
    PF_REPORT_FIELD(avg_win); PF_REPORT_FIELD(avg_win_pct);
    PF_REPORT_FIELD(avg_loss); PF_REPORT_FIELD(avg_loss_pct);
    PF_REPORT_FIELD(ratio_avg_win_avg_loss); PF_REPORT_FIELD(largest_win);
    PF_REPORT_FIELD(largest_win_pct); PF_REPORT_FIELD(largest_loss);
    PF_REPORT_FIELD(largest_loss_pct); PF_REPORT_FIELD(commission_paid);
    PF_REPORT_FIELD(expectancy); PF_REPORT_FIELD(max_consecutive_wins);
    PF_REPORT_FIELD(max_consecutive_losses); PF_REPORT_FIELD(avg_bars_in_trade);
    PF_REPORT_FIELD(avg_bars_in_wins); PF_REPORT_FIELD(avg_bars_in_losses);
#undef PF_REPORT_FIELD
    return result;
}

inline Json report_equity_stats(const pf_equity_stats_t& stats, const pf_equity_stats_t* previous = nullptr) {
    Json result = Json::object({});
#define PF_REPORT_FIELD(field) \
    if (!previous || !same_report_number(previous->field, stats.field)) \
        result.members[#field] = report_number(stats.field)
    PF_REPORT_FIELD(max_equity_drawdown); PF_REPORT_FIELD(max_equity_drawdown_pct);
    PF_REPORT_FIELD(max_equity_runup); PF_REPORT_FIELD(max_equity_runup_pct);
    PF_REPORT_FIELD(buy_hold_return); PF_REPORT_FIELD(buy_hold_return_pct);
    PF_REPORT_FIELD(sharpe_monthly); PF_REPORT_FIELD(sortino_monthly);
    PF_REPORT_FIELD(sharpe_bar); PF_REPORT_FIELD(sortino_bar); PF_REPORT_FIELD(cagr);
    PF_REPORT_FIELD(calmar); PF_REPORT_FIELD(recovery_factor);
    PF_REPORT_FIELD(time_in_market_pct); PF_REPORT_FIELD(open_pl);
#undef PF_REPORT_FIELD
    return result;
}

template<class Value, class Serialize>
inline Json report_array(const Value* values, std::int64_t count, Serialize serialize) {
    if (count < 0 || (count && !values)) throw std::runtime_error("invalid native report array");
    Json result;
    result.kind = Json::Kind::Array;
    for (std::int64_t index = 0; index < count; ++index)
        result.items.push_back(serialize(values[index]));
    return result;
}

// Array lengths are scalar fields even when the rows are handed over
// separately. Read them from the report, never from the size of a suffix.
inline Json report_scalars(const pf_report_t& report, const pf_report_t* previous) {
    Json result = Json::object({});
#define PF_REPORT_FIELD(field) \
    if (!previous || !same_report_number(previous->field, report.field)) \
        result.members[#field] = report_number(report.field)
    PF_REPORT_FIELD(total_trades); PF_REPORT_FIELD(trades_len);
    PF_REPORT_FIELD(input_bars_processed); PF_REPORT_FIELD(script_bars_processed);
    PF_REPORT_FIELD(security_feeds_total); PF_REPORT_FIELD(security_complete_total);
    PF_REPORT_FIELD(security_partial_total); PF_REPORT_FIELD(magnifier_sub_bars_total);
    PF_REPORT_FIELD(magnifier_sample_ticks_total); PF_REPORT_FIELD(input_tf_seconds);
    PF_REPORT_FIELD(script_tf_seconds); PF_REPORT_FIELD(script_tf_ratio);
    PF_REPORT_FIELD(needs_aggregation); PF_REPORT_FIELD(bar_magnifier_enabled);
    PF_REPORT_FIELD(security_diag_len); PF_REPORT_FIELD(trace_len); PF_REPORT_FIELD(trace_names_len);
    PF_REPORT_FIELD(equity_curve_len); PF_REPORT_FIELD(broker_state_hash_len);
    PF_REPORT_FIELD(net_profit);
#undef PF_REPORT_FIELD
    const auto* old = previous ? &previous->metrics : nullptr;
    Json metrics = Json::object({});
    const auto add = [&](const char* name, Json group) {
        if (!group.members.empty()) metrics.members[name] = std::move(group);
    };
    add("all", report_stats(report.metrics.all, old ? &old->all : nullptr));
    add("longs", report_stats(report.metrics.longs, old ? &old->longs : nullptr));
    add("shorts", report_stats(report.metrics.shorts, old ? &old->shorts : nullptr));
    add("equity", report_equity_stats(report.metrics.equity, old ? &old->equity : nullptr));
    if (!metrics.members.empty()) result.members["metrics"] = std::move(metrics);
    return result;
}

inline Json native_report_json(const pf_report_t& report,
                              const std::map<std::string, std::size_t>& starts = {},
                              const pf_report_t* previous = nullptr) {
    auto result = report_scalars(report, previous);
    const auto array = [&](const std::string& name, const auto* values, std::int64_t count, auto serialize) {
        if (count < 0 || (count && !values)) throw std::runtime_error("invalid native report array");
        const auto found = starts.find(name);
        const auto offset = found == starts.end() ? 0 : std::min<std::size_t>(found->second, count);
        return report_array(values ? values + offset : nullptr, count - offset, serialize);
    };
    result.members["trades"] = array("trades", report.trades, report.trades_len, report_trade);
    result.members["equity_curve"] = array("equity_curve", report.equity_curve, report.equity_curve_len,
        [](const pf_equity_point_t& point) { return Json::object({
            {"time_ms", report_number(point.time_ms)},
            {"equity", report_number(point.equity)},
            {"open_profit", report_number(point.open_profit)}}); });
    result.members["security_diag"] = array("security_diag", report.security_diag, report.security_diag_len,
        [](const pf_security_diag_t& diag) { return Json::object({
            {"sec_id", report_number(diag.sec_id)}, {"feed_count", report_number(diag.feed_count)},
            {"complete_count", report_number(diag.complete_count)},
            {"partial_count", report_number(diag.partial_count)}}); });
    result.members["trace"] = array("trace", report.trace, report.trace_len,
        [](const pf_trace_entry_t& trace) { return Json::object({
            {"timestamp", report_number(trace.timestamp)}, {"bar_index", report_number(trace.bar_index)},
            {"name_id", report_number(trace.name_id)}, {"value", report_number(trace.value)}}); });
    result.members["trace_names"] = array("trace_names", report.trace_names, report.trace_names_len,
        [](const char* name) { return Json::string(name ? name : ""); });
    result.members["broker_state_hash"] = array("broker_state_hash", report.broker_state_hash, report.broker_state_hash_len,
        [](std::uint64_t hash) { return report_number(hash); });
    return result;
}

inline Json report_point(const pf_equity_point_t& point) {
    return Json::object({{"time_ms", report_number(point.time_ms)},
        {"equity", report_number(point.equity)},
        {"open_profit", report_number(point.open_profit)}});
}

// Without `with_rows` the caller took the trades, the equity points and the
// state hashes as they were handed over.
inline Json native_report_json(const pineforge::report::LiveReportPatch& patch,
                               bool with_rows = true, const pf_report_t* previous = nullptr) {
    const auto& report = patch.scalars;
    if (report.trades || report.equity_curve || report.security_diag || report.trace
        || report.trace_names || report.broker_state_hash || report.trace_len)
        throw std::runtime_error("invalid carried report scalar block");
    auto fields = report_scalars(report, previous);
    const auto array = [](const auto& suffix, auto serialize) {
        if (suffix.offset > suffix.logical_length
            || suffix.rows.size() != suffix.logical_length - suffix.offset)
            throw std::runtime_error("invalid carried report array patch");
        return report_array(suffix.rows.data(), static_cast<std::int64_t>(suffix.rows.size()), serialize);
    };
    fields.members["trace"].kind = Json::Kind::Array;
    if (with_rows) {
        fields.members["trades"] = array(patch.trades, report_trade);
        fields.members["equity_curve"] = array(patch.equity, report_point);
        fields.members["broker_state_hash"] = array(patch.hashes, report_number<std::uint64_t>);
    }
    fields.members["security_diag"] = array(patch.security, [](const pf_security_diag_t& diag) {
        return Json::object({{"sec_id", report_number(diag.sec_id)},
            {"feed_count", report_number(diag.feed_count)},
            {"complete_count", report_number(diag.complete_count)},
            {"partial_count", report_number(diag.partial_count)}});
    });
    fields.members["trace_names"] = array(patch.trace_names, [](const std::string& name) {
        return Json::string(name);
    });
    return fields;
}

class ReportDeltas {
    // Keep only the previous input's values. Array storage belongs to the
    // caller and may go away as soon as update returns.
    struct Scalars {
        pf_report_t report;
        std::string deployment;
        std::uint64_t cursor, state_hash;
        double equity;

        Scalars(const pf_report_t& source, const std::string& id, std::uint64_t input,
                std::uint64_t hash, double marked)
            : report(source), deployment(id), cursor(input), state_hash(hash), equity(marked) {
            report.trades = nullptr;
            report.equity_curve = nullptr;
            report.security_diag = nullptr;
            report.trace = nullptr;
            report.trace_names = nullptr;
            report.broker_state_hash = nullptr;
        }
    };
    const pf_report_t* previous_report() const {
        return scalars_ ? &scalars_->report : nullptr;
    }
public:
    // A retained document keeps its scalar members and the items of the newest
    // patch in the process. With a spool directory every settled array item
    // goes to an anonymous file there; without one it stays in memory.
    explicit ReportDeltas(bool retain_document = false, bool delta_v2 = false,
                          std::string chart_timezone = {}, std::string spool_directory = {})
        : document_(retain_document || delta_v2
              ? std::make_unique<SpooledReportDocument>(std::move(spool_directory), Json::object({}))
              : nullptr),
          delta_v2_(delta_v2),
          // Native metrics use UTC when the optional chart clock is empty.
          chart_timezone_(delta_v2 && chart_timezone.empty()
              ? "UTC" : std::move(chart_timezone)) {}

    std::string update(const pf_report_t& report, const std::string& deployment,
                       std::uint64_t cursor, std::uint64_t state_hash,
                       std::optional<double> marked_equity = std::nullopt,
                       const std::function<void(const std::string&)>& commit = {}) {
        if (report.trace_len != 0)
            throw std::runtime_error("cumulative report deltas require tracing to remain disabled");
        std::map<std::string, std::size_t> starts;
        for (const auto* name : {"equity_curve", "trace", "trace_names", "broker_state_hash"}) {
            const auto found = array_sizes_.find(name);
            const auto size = found == array_sizes_.end() ? 0 : found->second;
            starts[name] = size ? size - 1 : 0;
        }
        starts["trades"] = closed_trade_high_water_
            ? closed_trade_high_water_ - 1 : 0;
        starts["security_diag"] = 0;
        auto fields = native_report_json(report, starts, previous_report());
        Json arrays = Json::object({});
        for (const auto* name : {"trades", "equity_curve", "security_diag", "trace", "trace_names", "broker_state_hash"}) {
            auto values = std::move(fields.members[name]);
            const auto current_size = [&]() -> std::size_t {
                if (name == std::string("trades"))
                    return static_cast<std::size_t>(report.trades_len);
                if (name == std::string("equity_curve"))
                    return static_cast<std::size_t>(report.equity_curve_len);
                if (name == std::string("security_diag"))
                    return static_cast<std::size_t>(report.security_diag_len);
                if (name == std::string("trace"))
                    return static_cast<std::size_t>(report.trace_len);
                if (name == std::string("trace_names"))
                    return static_cast<std::size_t>(report.trace_names_len);
                return static_cast<std::size_t>(report.broker_state_hash_len);
            }();
            const auto offset = std::min<std::size_t>(starts[name], current_size);
            arrays.members[name] = Json::object({{"offset", report_number(offset)}, {"items", std::move(values)}});
            fields.members.erase(name);
        }
        Json closed;
        closed.kind = Json::Kind::Array;
        // Both arrays start at the last closed trade. Reuse its number
        // tokens and those of newly closed rows from the trades suffix.
        const auto& trades = arrays.at("trades").at("items").items;
        auto closed_trade_high_water = closed_trade_high_water_;
        std::size_t closed_trade_visits = 0;
        if (closed_trade_high_water_ > 0) {
            if (closed_trade_high_water_ > static_cast<std::size_t>(report.trades_len)
                || report.trades[closed_trade_high_water_ - 1].open_at_end)
                throw std::runtime_error("cumulative report closed-trade prefix regressed");
            ++closed_trade_visits;
            closed.items.push_back(trades.front());
        }
        for (std::size_t index = closed_trade_high_water_;
             index < static_cast<std::size_t>(report.trades_len); ++index) {
            ++closed_trade_visits;
            // fill_trades_section emits closed rows before range-end open rows,
            // so a closed row after this open suffix is unreachable by design.
            if (report.trades[index].open_at_end)
                break;
            closed.items.push_back(trades[closed.items.size()]);
            ++closed_trade_high_water;
        }
        arrays.members["closed_trades"] = Json::object({
            {"offset", report_number(std::min(starts["trades"], closed_trade_high_water))},
            {"items", std::move(closed)}});
        // Without starting capital, keep adjusting the sample by the change in open profit.
        if (!marked_equity && report.equity_curve_len) {
            const auto& point = report.equity_curve[report.equity_curve_len - 1];
            marked_equity = point.equity + (report.metrics.equity.open_pl - point.open_profit);
        }
        Scalars next{report, deployment, cursor, state_hash, marked_equity.value_or(0.0)};
        auto delta = Json::object({{"schema_version", Json::string("pineforge-native-report-delta/v1")},
            {"fields", report_fields(std::move(fields), next)}, {"arrays", std::move(arrays)}});
        if (delta_v2_) prepare_v2(delta, cursor, cursor);
        auto payload = delta.dump();
        // Match the carried-patch path: a refused commit must leave the
        // retained document and its prefix counters at the committed input.
        if (commit) commit(payload);
        if (delta_v2_) ratios_cursor_ = cursor;
        closed_trade_high_water_ = closed_trade_high_water;
        closed_trade_visits_ += closed_trade_visits;
        scalars_ = std::move(next);
        if (document_)
            document_->apply(delta);
        array_sizes_["trades"] = static_cast<std::size_t>(report.trades_len);
        array_sizes_["equity_curve"] = static_cast<std::size_t>(report.equity_curve_len);
        array_sizes_["security_diag"] = static_cast<std::size_t>(report.security_diag_len);
        array_sizes_["trace"] = static_cast<std::size_t>(report.trace_len);
        array_sizes_["trace_names"] = static_cast<std::size_t>(report.trace_names_len);
        array_sizes_["broker_state_hash"] = static_cast<std::size_t>(report.broker_state_hash_len);
        return payload;
    }
    std::string update(const pineforge::report::LiveReportPatch& patch,
                       const std::string& deployment, std::uint64_t cursor,
                       std::uint64_t state_hash,
                       const std::function<void(const std::string&)>& commit = {}) {
        return carry(patch, deployment, cursor, state_hash, commit, false);
    }
    // The first read of a run, which hands over every trade its warm-up closed
    // and every equity point and state hash it recorded. `read` reads the report
    // with the visitor it is given and returns the patch; `state_hash` is called
    // after it. A row goes to the retained document as it arrives. Only the last
    // one of each array stays here, and with the last closed trade the open ones,
    // as after any later read. The document then is the one update() leaves, and
    // write_first() gives the bytes update() returns. A run that was loaded stands
    // behind `cursor` inputs already.
    void begin(const std::function<pineforge::report::LiveReportPatch(
                   const pineforge::report::LiveReportVisitor&)>& read,
               const std::string& deployment,
               const std::function<std::uint64_t()>& state_hash, std::uint64_t cursor = 0) {
        if (!document_ || !array_sizes_.empty())
            throw std::logic_error("a first live report needs an empty retained document");
        std::size_t rows = 0, closed = 0, points = 0, hashes = 0;
        std::vector<std::string> tail; // the last closed row, then the open rows
        std::vector<pf_security_diag_t> security;
        std::vector<std::string> names;
        pineforge::report::LiveReportVisitor visitor;
        visitor.trade = [&](std::size_t index, const pf_trade_t& row) {
            if (index != rows++) throw std::runtime_error("invalid carried report array patch");
            auto text = report_trade(row).dump();
            if (!row.open_at_end) {
                if (index != closed++)
                    throw std::runtime_error("invalid carried report open-trade boundary");
                document_->append("closed_trades", {text});
                if (!tail.empty()) document_->append("trades", std::exchange(tail, {}));
            }
            tail.push_back(std::move(text));
        };
        visitor.security = [&](std::size_t, const pf_security_diag_t& row) { security.push_back(row); };
        visitor.name = [&](std::size_t, std::string_view name) { names.emplace_back(name); };
        visitor.point = [&](std::size_t index, const pf_equity_point_t& row) {
            if (index != points++) throw std::runtime_error("invalid carried report array patch");
            document_->append("equity_curve", {report_point(row).dump()});
        };
        visitor.hash = [&](std::size_t index, std::uint64_t value) {
            if (index != hashes++) throw std::runtime_error("invalid carried report array patch");
            document_->append("broker_state_hash", {report_number(value).dump()});
        };
        for (const auto* name : {"closed_trades", "equity_curve", "broker_state_hash"})
            document_->append(name, {}); // present even when no row comes
        auto patch = read(visitor);
        if (rows != patch.trades.logical_length || closed != patch.closed_trades
            || points != patch.equity.logical_length || hashes != patch.hashes.logical_length)
            throw std::runtime_error("invalid carried report array patch");
        document_->append("trades", std::move(tail));
        patch.security.rows = std::move(security);
        patch.trace_names.rows = std::move(names);
        carry(patch, deployment, cursor, state_hash(), {}, true);
        closed_trade_visits_ += closed + (rows > closed);
    }
    // The delta of the read begin() took, until the next update: its arrays
    // are the document's own, each from its first row.
    void write_first(ReportByteSink& sink) const {
        if (first_delta_.empty()) throw std::logic_error("the first live report was not taken or has passed");
        sink.write("{\"arrays\":{");
        bool first = true;
        document_->visit_arrays([&](const std::string& name, const SpooledReportArray& array) {
            if (!first) sink.write(",");
            first = false;
            sink.write(Json::quote(name));
            sink.write(":{\"items\":");
            array.write(sink);
            sink.write(",\"offset\":0}");
        });
        sink.write("},");
        sink.write(std::string_view(first_delta_).substr(1));
    }
private:
    // `rows_taken`: begin() has already put the trades, the equity points and
    // the state hashes into the document.
    std::string carry(const pineforge::report::LiveReportPatch& patch,
                      const std::string& deployment, std::uint64_t cursor,
                      std::uint64_t state_hash,
                      const std::function<void(const std::string&)>& commit, bool rows_taken) {
        const auto expected_start = [&](const char* name) {
            const auto found = array_sizes_.find(name);
            return found == array_sizes_.end() || !found->second ? 0 : found->second - 1;
        };
        if (patch.trades.offset != (closed_trade_high_water_ ? closed_trade_high_water_ - 1 : 0)
            || patch.equity.offset != std::min(expected_start("equity_curve"), patch.equity.logical_length)
            || patch.hashes.offset != std::min(expected_start("broker_state_hash"), patch.hashes.logical_length)
            || patch.trace_names.offset != std::min(expected_start("trace_names"), patch.trace_names.logical_length)
            || patch.security.offset != 0
            || patch.closed_trades < closed_trade_high_water_
            || patch.closed_trades > patch.trades.logical_length
            || patch.scalars.trades_len < 0
            || static_cast<std::size_t>(patch.scalars.trades_len) != patch.trades.logical_length
            || patch.scalars.equity_curve_len < 0
            || static_cast<std::size_t>(patch.scalars.equity_curve_len) != patch.equity.logical_length
            || patch.scalars.security_diag_len < 0
            || static_cast<std::size_t>(patch.scalars.security_diag_len) != patch.security.logical_length
            || patch.scalars.broker_state_hash_len < 0
            || static_cast<std::size_t>(patch.scalars.broker_state_hash_len) != patch.hashes.logical_length
            || patch.scalars.trace_names_len < 0
            || static_cast<std::size_t>(patch.scalars.trace_names_len) != patch.trace_names.logical_length)
            throw std::runtime_error("cumulative carried report prefix or length regressed");
        auto fields = native_report_json(patch, !rows_taken, previous_report());
        Json arrays = Json::object({});
        const auto put = [&](const char* name, std::size_t offset) {
            arrays.members[name] = Json::object({
                {"offset", report_number(offset)}, {"items", std::move(fields.members[name])}});
            fields.members.erase(name);
        };
        if (!rows_taken) {
            put("trades", patch.trades.offset);
            put("equity_curve", patch.equity.offset);
            put("broker_state_hash", patch.hashes.offset);
        }
        put("security_diag", patch.security.offset);
        put("trace", 0);
        put("trace_names", patch.trace_names.offset);
        Json closed;
        closed.kind = Json::Kind::Array;
        std::size_t closed_trade_visits = 0;
        for (std::size_t i = 0; i < patch.trades.rows.size(); ++i) {
            ++closed_trade_visits;
            const auto absolute = patch.trades.offset + i;
            if (absolute >= patch.closed_trades) {
                if (!patch.trades.rows[i].open_at_end)
                    throw std::runtime_error("invalid carried report open-trade boundary");
                break;
            }
            if (patch.trades.rows[i].open_at_end)
                throw std::runtime_error("cumulative report closed-trade prefix regressed");
            if (!rows_taken) closed.items.push_back(arrays.at("trades").at("items").items[i]);
        }
        if (!rows_taken) arrays.members["closed_trades"] = Json::object({
            {"offset", report_number(std::min(patch.trades.offset, patch.closed_trades))},
            {"items", std::move(closed)}});
        Scalars next{patch.scalars, deployment, cursor, state_hash, patch.marked_equity};
        auto delta = Json::object({{"schema_version", Json::string("pineforge-native-report-delta/v1")},
            {"fields", report_fields(std::move(fields), next)}, {"arrays", std::move(arrays)}});
        if (delta_v2_) {
            if (!patch.chart_timezone.empty() && patch.chart_timezone != chart_timezone_)
                throw std::runtime_error("report ratio clock changed");
            prepare_v2(delta, cursor, patch.interval_ratios ? patch.ratios_as_of_input : cursor);
        } else if (patch.interval_ratios) {
            delta.members["ratios_as_of_input"] = report_number(patch.ratios_as_of_input);
            // Export needs the same civil-month clock as the live ratio pass.
            delta.members["ratio_context"] = Json::object({
                {"chart_timezone", Json::string(patch.chart_timezone)}});
        }
        // begin() asks for no payload: write_first() gives it in pieces.
        auto payload = rows_taken ? std::string{} : delta.dump();
        // The engine may have advanced a refused input. Publish every report
        // member only after the callback makes its payload durable.
        if (commit) commit(payload);
        if (delta_v2_) ratios_cursor_ = patch.interval_ratios ? patch.ratios_as_of_input : cursor;
        array_sizes_["trades"] = patch.trades.logical_length;
        array_sizes_["equity_curve"] = patch.equity.logical_length;
        array_sizes_["security_diag"] = patch.security.logical_length;
        array_sizes_["broker_state_hash"] = patch.hashes.logical_length;
        array_sizes_["trace"] = 0;
        array_sizes_["trace_names"] = patch.trace_names.logical_length;
        closed_trade_high_water_ = patch.closed_trades;
        closed_trade_visits_ += closed_trade_visits;
        scalars_ = std::move(next);
        if (document_) document_->apply(delta);
        first_delta_.clear();
        if (rows_taken) {
            delta.members.erase("arrays");
            first_delta_ = delta.dump();
        }
        return payload;
    }
public:
    std::string final_ratio_refresh() {
        if (!document_)
            throw std::runtime_error("cumulative report document was not retained");
        auto& document = document_->scalars();
        if (delta_v2_) {
            const auto cursor = document.at("input_cursor").integer<std::uint64_t>();
            if (ratios_cursor_ == cursor) return {};
            const auto previous = document.at("report").at("metrics").at("equity");
            // Terminal only, including a refused advanced engine: use solely
            // the report that was published after the last successful commit.
            refresh_report_ratios(*document_, chart_timezone_);
            Json fields = Json::object({});
            auto changes = changed_report_fields(previous,
                document.at("report").at("metrics").at("equity"));
            if (!changes.members.empty())
                fields.members["report"] = Json::object({
                    {"metrics", Json::object({{"equity", std::move(changes)}})}});
            ratios_cursor_ = cursor;
            return Json::object({
                {"schema_version", Json::string("pineforge-native-report-delta/v2")},
                {"fields", std::move(fields)}, {"arrays", Json::object({})},
                {"kind", Json::string("final")}, {"ratios", ratio_metadata(cursor, cursor)}}).dump();
        }
        const auto* as_of = document.find("ratios_as_of_input");
        if (!as_of) return {};
        const auto cursor = document.at("input_cursor").integer<std::uint64_t>();
        if (as_of->integer<std::uint64_t>() == cursor) return {};
        // Terminal only: the engine may include a refused input. Refresh the
        // committed curve in the one retained document, as read-only export
        // does, and emit a ratio-only patch. No later update may follow this.
        refresh_report_ratios(*document_,
            document.at("ratio_context").at("chart_timezone").text());
        document.members["ratios_as_of_input"] = report_number(cursor);
        Json ratios = Json::object({});
        const auto& equity = document.at("report").at("metrics").at("equity");
        for (const auto* name : {"sharpe_monthly", "sharpe_bar", "sortino_bar", "sortino_monthly"})
            ratios.members[name] = equity.at(name);
        auto fields = Json::object({});
        fields.members["report"] = Json::object({
            {"metrics", Json::object({{"equity", std::move(ratios)}})}});
        return Json::object({
            {"schema_version", Json::string("pineforge-native-report-delta/v1")},
            {"fields", std::move(fields)},
            {"arrays", Json::object({})},
            {"ratios_as_of_input", report_number(cursor)},
            {"ratio_context", document.at("ratio_context")}}).dump();
    }
    std::string json() const {
        if (!document_)
            throw std::runtime_error("cumulative report document was not retained");
        return document_->json();
    }
    std::string full_json() const {
        return json();
    }
    // The bytes of full_json(), in order, without building them: settled array
    // items go to the sink straight from their spool.
    void write_full(ReportByteSink& sink) const {
        if (!document_)
            throw std::runtime_error("cumulative report document was not retained");
        document_->write(sink);
    }
    std::size_t closed_trade_visits() const noexcept { return closed_trade_visits_; }
private:
    Json report_fields(Json fields, const Scalars& next) const {
        Json changes = Json::object({});
        auto& out = changes.members;
        if (!scalars_) out["schema_version"] = Json::string("pineforge-native-report/v1");
        if (!scalars_ || next.deployment != scalars_->deployment)
            out["deployment"] = Json::string(next.deployment);
        if (!scalars_ || next.cursor != scalars_->cursor)
            out["input_cursor"] = report_number(next.cursor);
        if (!scalars_ || next.state_hash != scalars_->state_hash)
            out["state_hash"] = Json::string(std::to_string(next.state_hash));
        const bool had_curve = scalars_ && scalars_->report.equity_curve_len;
        if (next.report.equity_curve_len) {
            if (!had_curve || !same_report_number(next.equity, scalars_->equity))
                out["equity"] = report_number(next.equity);
            const auto open = next.report.metrics.equity.open_pl;
            if (!had_curve || !same_report_number(open, scalars_->report.metrics.equity.open_pl))
                out["open_profit"] = report_number(open);
        } else if (!scalars_ || had_curve) {
            out["equity"] = Json{};
            out["open_profit"] = Json{};
        }
        if (!fields.members.empty()) out["report"] = std::move(fields);
        return changes;
    }
    Json ratio_metadata(std::uint64_t cursor, std::uint64_t as_of) const {
        return Json::object({{"as_of_input", report_number(as_of)},
            {"chart_timezone", Json::string(chart_timezone_)},
            {"exact", Json::boolean(cursor == as_of)}});
    }
    void prepare_v2(Json& delta, std::uint64_t cursor, std::uint64_t as_of) const {
        delta.members["schema_version"] = Json::string("pineforge-native-report-delta/v2");
        delta.members["kind"] = Json::string("input");
        delta.members["ratios"] = ratio_metadata(cursor, as_of);
        auto& arrays = delta.members["arrays"].members;
        for (auto it = arrays.begin(); it != arrays.end();) {
            const auto* previous = document_->array(it->first);
            if (!previous) { ++it; continue; } // Bootstrap includes empty arrays.
            auto& patch = it->second;
            auto offset = patch.at("offset").integer<std::size_t>();
            auto& items = patch.members["items"].items;
            std::size_t unchanged = 0;
            while (unchanged < items.size() && offset + unchanged < previous->size() &&
                   items[unchanged].dump() == previous->item(offset + unchanged))
                ++unchanged;
            offset += unchanged;
            items.erase(items.begin(), items.begin() + unchanged);
            if (items.empty() && offset == previous->size())
                it = arrays.erase(it);
            else {
                patch.members["offset"] = report_number(offset);
                ++it;
            }
        }
    }
    std::unique_ptr<SpooledReportDocument> document_;
    std::optional<Scalars> scalars_;
    std::map<std::string, std::size_t> array_sizes_;
    std::string first_delta_; // the delta begin() took, without its arrays
    std::size_t closed_trade_high_water_ = 0;
    std::size_t closed_trade_visits_ = 0;
    bool delta_v2_ = false;
    std::string chart_timezone_;
    std::uint64_t ratios_cursor_ = 0;
};

}
