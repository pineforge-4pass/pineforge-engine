// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include <ctime>

namespace pineforge::batch {
namespace {
string utc(int64_t stamp) {
    std::time_t seconds = stamp / 1000 - (stamp % 1000 < 0);
    std::tm calendar{};
    char buffer[64];
    check(::gmtime_r(&seconds, &calendar) && calendar.tm_year >= -1899 && calendar.tm_year <= 8099 &&
          std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M UTC", &calendar), "invalid UTC date");
    return buffer;
}
template<class T> Value metric(T value) {
    if constexpr (std::is_floating_point_v<T>) return reported(value);
    else return Value(value);
}
#define FIELD(name) {#name, metric(s.name)}
Value stats(const pf_trade_stats_t& s) {
    return object({FIELD(num_trades),FIELD(num_wins),FIELD(num_losses),FIELD(num_even),
        FIELD(percent_profitable),FIELD(net_profit),FIELD(net_profit_pct),FIELD(gross_profit),
        FIELD(gross_profit_pct),FIELD(gross_loss),FIELD(gross_loss_pct),FIELD(profit_factor),
        FIELD(avg_trade),FIELD(avg_trade_pct),FIELD(avg_win),FIELD(avg_win_pct),FIELD(avg_loss),
        FIELD(avg_loss_pct),FIELD(ratio_avg_win_avg_loss),FIELD(largest_win),FIELD(largest_win_pct),
        FIELD(largest_loss),FIELD(largest_loss_pct),FIELD(commission_paid),FIELD(expectancy),
        FIELD(max_consecutive_wins),FIELD(max_consecutive_losses),FIELD(avg_bars_in_trade),
        FIELD(avg_bars_in_wins),FIELD(avg_bars_in_losses)});
}
Value stats(const pf_equity_stats_t& s) {
    return object({FIELD(max_equity_drawdown),FIELD(max_equity_drawdown_pct),FIELD(max_equity_runup),
        FIELD(max_equity_runup_pct),FIELD(buy_hold_return),FIELD(buy_hold_return_pct),
        {"sharpe_tv",metric(s.sharpe_monthly)},{"sortino_tv",metric(s.sortino_monthly)},
        FIELD(sharpe_bar),FIELD(sortino_bar),FIELD(cagr),FIELD(calmar),FIELD(recovery_factor),
        FIELD(time_in_market_pct),FIELD(open_pl)});
}
#undef FIELD

Value runtime(const Options& o, const Inputs& in, const Run& run) {
    const auto& r = run.report;
    auto result = object({{"input_tf",o.input_tf},{"script_tf",o.script_tf},
        {"input_tf_seconds",r.input_tf_seconds},{"script_tf_seconds",r.script_tf_seconds},
        {"script_tf_ratio",r.script_tf_ratio},{"needs_aggregation",bool(r.needs_aggregation)},
        {"bar_magnifier",*o.magnify},{"magnifier_samples",o.samples},{"magnifier_dist",o.distribution},
        {"magnifier_volume_weighted",o.weighted},{"trade_start_ms",o.start ? Value(*o.start) : Value{}},
        {"chart_tz",o.zone}});
    if (!run.info.keys.empty()) result["syminfo"] = run.info;
    if (!in.feed_record.null()) result["symbol_feeds"] = in.feed_record;
    if (!in.own_feeds.empty()) result["own_feeds"] = in.own_feed_record;
    if (in.aux_security.count)
        result["aux_security_feed"] = object({{"input_tf",o.aux_input_tf},
            {"source_file_sha256",in.aux_security.raw_digest},{"source_values_sha256",in.aux_security.digest}});
    if (o.outputs) result["outputs"] = true;
    if (o.selected) result["report_window"] = in.window;
    return result;
}

void annualization(Value& diag, const Run& run, const Rows& rows, bool selected) {
    const auto& e = run.report.metrics.equity;
    if (!std::isfinite(e.cagr) || (!rows.report.equity.size && !run.extent) ||
        rows.last.time_ms <= rows.first.time_ms) return;
    const auto span = static_cast<double>(static_cast<std::uint64_t>(rows.last.time_ms) -
                                          static_cast<std::uint64_t>(rows.first.time_ms));
    string form = "simple_proportional_subday";
    if (span >= 86400000) {
        auto fn = PF_BATCH_OPTION(run.lib, strategy_initial_capital);
        double capital = fn ? fn(run.state) : 0;
        if (!(capital > 0 && std::isfinite(capital))) {
            if (!selected && (rows.first.open_profit != 0 || rows.early)) return;
            capital = rows.first.equity;
        }
        const double final = rows.last.equity + (e.open_pl - rows.last.open_profit);
        if (!(capital > 0 && final > 0 && std::isfinite(capital) && std::isfinite(final))) return;
        const auto years = span / (365.25 * 86400 * 1000);
        if (std::isfinite((std::pow(final / capital, 1.0 / years) - 1.0) * 100.0)) return;
        form = "simple_proportional_overflow";
    }
    auto reason = object({{"cagr",form}});
    if (!std::isnan(e.calmar)) reason["calmar"] = form;
    diag["annualization"] = std::move(reason);
}
Value diagnostics(const Options& o, const Run& run, const Rows& rows, const Value& samples) {
    const auto& r = run.report;
    auto d = object({{"input_bars_processed",r.input_bars_processed},
        {"script_bars_processed",r.script_bars_processed},{"magnifier_sub_bars_total",r.magnifier_sub_bars_total},
        {"magnifier_sample_ticks_total",r.magnifier_sample_ticks_total},
        {"bar_magnifier_enabled",bool(r.bar_magnifier_enabled)}});
    annualization(d, run, rows, o.selected);
    if (auto fn = PF_BATCH_OPTION(run.lib, pf_report_scratch_arena_stats); fn && o.metrics.empty()) {
        std::uint64_t high{}, capacity{};
        check(!fn(&high, &capacity), "cannot read arena statistics");
        d["scratch_arena_high_water_bytes"] = high;
        d["scratch_arena_bytes"] = capacity;
    }
    d["run_profile"] = o.jailed ? "jailed" : "unjailed";
    d["scratch_arena_jailed"] = o.jailed;
    if (auto fn = PF_BATCH_OPTION(run.lib, pf_report_cache_stats)) {
        std::uint64_t resident{}, bypasses{};
        check(!fn(run.state, &resident, &bypasses), "cannot read cache statistics");
        if (bypasses) {
            d["cache_resident_bytes"] = resident;
            d["cache_bypass_reason"] = "alloc_failed";
            d["allocation_bypass_count"] = bypasses;
        }
    }
    if (auto fn = PF_BATCH_OPTION(run.lib, strategy_get_run_warnings)) {
        try {
            const auto raw = parse(text(fn(run.state)));
            Value warnings = array();
            if (raw.kind == Value::Kind::Array) for (const auto& w : raw.items) {
                if (w.get("args").kind == Value::Kind::Object && w.get("code").kind == Value::Kind::String)
                    warnings.items.push_back(object({{"args",w.at("args")},{"code",w.at("code")}}));
            }
            if (!warnings.items.empty()) d["warnings"] = std::move(warnings);
        } catch (const std::runtime_error&) {} // The reference ignores malformed optional warnings.
    }
    if (o.bench) {
        auto mag = object({{"enabled",*o.magnify},{"samples",o.samples},{"dist",o.distribution},
                           {"volume_weighted",o.weighted}});
        d["timing"] = object({{"mode","run_backtest_full"},{"warmup",o.warmup},{"repeats",o.repeats},
                              {"samples_ns",samples},{"magnifier",mag}});
        d["throughput"] = object({{"items_processed",r.input_bars_processed},{"samples_ns",samples},
                                  {"magnifier_mode",*o.magnify ? "with_magnifier" : "no_magnifier"}});
    }
    return d;
}
} // namespace

Value outputs_document(const Run& run, const Rows& rows, bool summary) {
    const auto& lib = run.lib;
    const auto state = run.state;
    const auto manifest = PF_BATCH_API(lib,strategy_outputs_manifest);
    char error[512]{};
    std::size_t size{};
    manifest(state,nullptr,0,&size,error,sizeof error);
    string raw(size,'\0');
    check(size && !manifest(state,raw.data(),size,&size,error,sizeof error) &&
          size && size <= raw.size(), "invalid output manifest");
    raw.resize(size-1);
    const auto doc = parse(raw);
    auto result = object({{"schema_version","pineforge-outputs/v1"},
        {"message_format",doc.has("message_format") ? doc.at("message_format") : Value("pineforge/v1")},
        {"manifest_sha256",sha(raw)},{"manifest",doc}});
    auto output_value = [](const Value& v, const Value& encoding) {
        if (v.null()) return Value{};
        if (encoding.value == "rgba-u32") return Value(static_cast<int64_t>(v.numeric()));
        return Value(v.numeric());
    };
    auto value = [](double d) { return std::isfinite(d) ? Value(d) : Value{}; };
    auto timestamp = [](int64_t t) { return t == INT64_MIN ? Value{} : Value(t); };
    const bool streamed = !rows.constants.null();
    Value constants = array();
    auto append_constant = [&](const Value& v) {
        Value encoding;
        for (const auto& e : doc.get("constants").items)
            if (e.at("index").integer() == static_cast<int64_t>(constants.items.size())) encoding = e.get("encoding");
        constants.items.push_back(output_value(v,encoding));
    };
    if (streamed) {
        for (const auto& v : rows.constants.items) append_constant(v);
    } else {
        auto copy = PF_BATCH_API(lib,strategy_outputs_constants_copy);
        int count = copy(state,nullptr,0);
        check(count >= 0,"missing output constants");
        vector<double> values(count);
        check(!count || copy(state,values.data(),count) == count,"incomplete output constants");
        for (double d : values) append_constant(value(d));
    }
    auto lines = array();
    for (const auto& e : doc.get("outputs").items) {
        if (e.get("kind").value != "hline") continue;
        const auto& k = e.get("price").get("constant");
        Value price;
        if (k.integral() && k.integer() >= 0 && static_cast<std::size_t>(k.integer()) < constants.items.size())
            price = constants.items[k.integer()];
        lines.items.push_back(object({{"output",e.at("id")},{"price",price}}));
    }
    const auto n = streamed ? static_cast<int64_t>(rows.recorded.items.size()) :
                   PF_BATCH_API(lib,strategy_outputs_bars_len)(state);
    if (!summary) {
        auto opens = array(), closes = array(), series = array();
        if (streamed) for (const auto& row : rows.recorded.items) {
            opens.items.push_back(row.at("open_ms"));
            closes.items.push_back(row.at("close_ms"));
        } else {
            auto copy = PF_BATCH_API(lib,strategy_outputs_bar_times_copy);
            int64_t open[4096], close[4096];
            for (int64_t offset = 0; offset < n; offset += 4096) {
                auto count = std::min<int64_t>(4096,n-offset);
                int64_t got = 0;
                check(!copy(state,offset,open,close,count,&got) && got == count, "output time read failed");
                for (int64_t i = 0; i < got; ++i) {
                    opens.items.push_back(timestamp(open[i]));
                    closes.items.push_back(timestamp(close[i]));
                }
            }
        }
        result["bars"] = object({{"open_ms",opens},{"close_ms",closes}});
        auto entries = doc.get("series").items;
        std::stable_sort(entries.begin(),entries.end(),[](const Value& a,const Value& b) {
            return a.at("slot").integer() < b.at("slot").integer();
        });
        int slots = PF_BATCH_API(lib,strategy_outputs_series_count)(state);
        for (const auto& entry : entries) {
            const auto slot = entry.at("slot").integer();
            check(slot >= 0 && slot < slots,"invalid output slot");
            auto values = array();
            auto add = [&](const Value& v) { values.items.push_back(output_value(v,entry.get("encoding"))); };
            if (streamed) {
                for (const auto& row : rows.recorded.items) add(row.items.at(3+slot));
            } else {
                auto copy = PF_BATCH_API(lib,strategy_outputs_series_copy);
                double buffer[4096];
                for (int64_t offset = 0; offset < n; offset += 4096) {
                    auto count = std::min<int64_t>(4096,n-offset);
                    int64_t got = 0;
                    check(!copy(state,static_cast<int>(slot),offset,buffer,count,&got) && got == count,
                          "output series read failed");
                    for (int64_t i = 0; i < got; ++i) add(value(buffer[i]));
                }
            }
            series.items.push_back(object({{"slot",slot},{"output",entry.at("output")},{"values",values}}));
        }
        result["series"] = std::move(series);
    }
    result["constants"] = std::move(constants);
    result["hlines"] = std::move(lines);
    if (summary) return result;
    auto events = array();
    auto append = [&](const Value& event) {
        const auto& outputs = doc.get("outputs").items;
        auto match = std::find_if(outputs.begin(),outputs.end(),[&](const Value& out) {
            return out.at("index").integer() == event.at("output_index").integer();
        });
        check(match != outputs.end(),"missing event output");
        const auto phase = event.at("phase").integer();
        const string label = phase == 0 ? "batch" : phase == 1 ? "warmup" : phase == 2 ? "realtime" : std::to_string(phase);
        auto item = object({{"sequence",event.at("sequence")},{"output",match->at("id")},
            {"bar_index",event.at("bar_index")},{"bar_open_ms",event.at("bar_open_ms")},
            {"bar_close_ms",event.at("bar_close_ms")},{"ordinal_in_bar",event.at("ordinal_in_bar")},
            {"phase",label},{"value",event.at("value")},{"message",event.at("message")}});
        if (match->get("kind").value == "alert") item["freq"] = match->get("freq");
        events.items.push_back(std::move(item));
    };
    if (streamed) for (const auto& event : rows.events.items) append(event);
    else {
        int count = PF_BATCH_API(lib,strategy_outputs_events_len)(state);
        auto get = PF_BATCH_API(lib,strategy_outputs_event_get);
        for (int i = 0; i < count; ++i) {
            pf_output_event_v1_t e{};
            check(!get(state,i,&e,sizeof e),"output event read failed");
            append(object({{"sequence",e.sequence},{"output_index",e.output_index},{"bar_index",e.bar_index},
                {"bar_open_ms",timestamp(e.bar_open_ms)},{"bar_close_ms",timestamp(e.bar_close_ms)},
                {"ordinal_in_bar",e.ordinal_in_bar},{"phase",e.phase},{"value",value(e.value)},
                {"message",e.message ? Value(e.message) : Value{}}}));
        }
    }
    result["events"] = std::move(events);
    return result;
}

Value Rows::summary(const pf_report_t& r) const {
    return object({{"total_trades",closed},{"wins",wins},{"losses",losses},
        {"win_rate_pct",round4(closed ? double(wins)/closed*100.0 : 0.0)},
        {"net_pnl",reported(r.net_profit)},{"avg_trade",reported(closed ? r.net_profit/closed : 0.0)},
        {"best_trade",reported(best)},{"worst_trade",reported(worst)},{"max_drawdown",reported(drawdown)},
        {"bars_processed",r.input_bars_processed}});
}

Report assemble(const Options& o, const Inputs& inputs, const Run& run, double elapsed,
                const Value& samples, Phases& phases) {
    const auto& b = inputs.chart;
    const auto first = o.selected ? inputs.window.at("feed").at("first_data_ms") : Value(b.data()[0].timestamp);
    const auto last = o.selected ? inputs.window.at("feed").at("last_data_ms") : Value(b.data()[b.count-1].timestamp);
    const auto input = object({{"ohlcv",o.chart},{"bars",b.count},{"first_ts",first},{"last_ts",last},
        {"first_time",first.null() ? Value{} : Value(utc(first.integer()))},
        {"last_time",last.null() ? Value{} : Value(utc(last.integer()))}});
    const auto applied = runtime(o, inputs, run);
    Report result(o.sink_fd >= 0 || o.jailed ? "" : o.directory);
    std::unique_ptr<Replay> replay;
    if (o.replay) {
        replay = std::make_unique<Replay>(o.directory);
        replay->verify(run.capture.companion, o, run.lib, run.state);
    }
    Rows rows(result, replay.get());
    rows.load(run.capture, o, run.lib, run.state, run.report);
    if (run.extent) {
        rows.first.time_ms = run.extent->first;
        rows.last.time_ms = run.extent->second;
        rows.last.equity = PF_BATCH_API(run.lib,strategy_initial_capital)(run.state) + run.report.net_profit;
    }
    const auto& m = run.report.metrics;
    auto metrics = object({{"all",stats(m.all)},{"longs",stats(m.longs)},
                           {"shorts",stats(m.shorts)},{"equity",stats(m.equity)}});
    auto doc = object({{"engine","pineforge"},{"input",input},{"applied_inputs",o.inputs},
        {"applied_overrides",o.overrides},{"applied_runtime",applied}});
    if (o.metrics.empty()) doc["elapsed_seconds"] = round4(elapsed);
    doc["summary"] = rows.summary(run.report);
    doc["diagnostics"] = diagnostics(o,run,rows,samples);
    Value outputs;
    if (o.outputs) outputs = outputs_document(run,rows,rows.external || !rows.reference.null());
    auto fp = fingerprint(o,inputs,run,applied);
    if (o.selected) check_window(inputs.window,applied,fp,rows);
    phases.advance(3);
    if (o.selected) doc["diagnostics"]["phase_timing"] = phases.timing();
    if (rows.reference.null() && !rows.external && o.metrics.empty()) {
        result.start = doc.dump();
        result.start.pop_back();
        result.start += ",\"trades\":[";
        result.middle = "],\"metrics\":" + metrics.dump() + ",\"equity_curve\":[";
        result.end = "]";
    } else {
        if (!rows.reference.null()) doc["report_sink"] = std::move(rows.reference);
        doc["metrics"] = std::move(metrics);
        result.start = doc.dump();
        result.start.pop_back();
    }
    if (replay) result.end += ",\"replay\":" + replay->scalars.dump();
    if (o.selected) {
        result.end += ",\"report_window\":" + inputs.window.dump();
        result.end += ",\"report_shape\":" + report_shape(result.equity.size,result.trades.size).dump();
    }
    if (o.outputs) result.end += ",\"outputs\":" + outputs.dump();
    result.end += ",\"fingerprint\":" + fp.dump() + "}\n";
    return result;
}
} // namespace pineforge::batch
