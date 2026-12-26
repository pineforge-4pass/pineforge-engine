// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include "market_facts.hpp"
#include <ctime>
#include <new>
#include <sys/resource.h>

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

// The bounds on the run's own lists that aren't its defaults, 0 for none. Null when
// all are. The settings receipt names them. A library without a receipt has no
// defaults, so there it is each number given.
Value list_limits(const Options& o, const Run& run) {
    if (!run.settings.null()) return run.settings.get("list_limits");
    const std::pair<const char*, std::optional<int64_t>> numbers[] = {
        {"array_elements",o.array_limit},{"matrix_elements",o.matrix_limit},{"map_pairs",o.map_limit}};
    Value given;
    for (const auto& [kind, number] : numbers) {
        if (!number.value_or(0)) continue;
        if (given.null()) given = object();
        given[kind] = *number;
    }
    return given;
}

Value runtime(const Options& o, const Inputs& in, const Run& run) {
    const auto& r = run.report;
    auto result = object({{"input_tf",o.input_tf},{"script_tf",o.script_tf},
        {"input_tf_seconds",r.input_tf_seconds},{"script_tf_seconds",r.script_tf_seconds},
        {"script_tf_ratio",r.script_tf_ratio},{"needs_aggregation",bool(r.needs_aggregation)},
        {"bar_magnifier",*o.magnify},{"magnifier_samples",o.samples},{"magnifier_dist",o.distribution},
        {"magnifier_volume_weighted",o.weighted},{"trade_start_ms",o.start ? Value(*o.start) : Value{}},
        {"chart_tz",o.zone}});
    if (auto limits = list_limits(o, run); !limits.null()) result["list_limits"] = std::move(limits);
    if (!run.info.keys.empty()) result["syminfo"] = run.info;
    if (!in.market.null()) result["market_profile"] = in.market;
    if (!in.feed_record.null()) result["symbol_feeds"] = in.feed_record;
    if (!in.own_feeds.empty()) result["own_feeds"] = in.own_feed_record;
    if (!in.recorded.empty()) {
        auto recorded = object();
        for (const auto& series : in.recorded)
            recorded[series.key] = object({{"rows",series.rows.times.size()},
                                           {"source_file_sha256",series.raw_digest}});
        result["recorded_series"] = std::move(recorded);
    }
    if (in.aux_security.count)
        result["aux_security_feed"] = object({{"input_tf",o.aux_input_tf},
            {"source_file_sha256",in.aux_security.raw_digest},{"source_values_sha256",in.aux_security.digest}});
    if (const auto& finer = in.aux_security_finer; !finer.raw_digest.empty())
        result["aux_security_finer_feed"] = object({{"input_tf",o.finer_input_tf},
            {"source_file_sha256",finer.raw_digest},{"source_values_sha256",finer.digest}});
    if (const auto& chart = in.magnifier_chart; chart.count)
        result["magnifier_chart"] = object({{"source_file_sha256",chart.raw_digest},
                                            {"source_values_sha256",chart.digest}});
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

// Reads the text of the run warnings in pieces of any size. A list in the arguments of a
// warning can have an item for every bar, so its items are handed on, one at a time, with the
// number of their list. The rest of the text is short and stays here, with that number in the
// place of the items.
class WarningText {
public:
    using Keep = std::function<void(std::size_t list, const string& row)>;
private:
    const Keep& keep_;
    string rest_, item_;
    std::size_t lists_ = 0;
    int depth_ = 0;
    bool quoted_ = false, escaped_ = false, listed_ = false, filled_ = false, readable_ = true;
    std::exception_ptr fault_;

    void end_item(bool last) {
        if (last && !filled_ && item_.find_first_not_of(" \t\r\n") == item_.npos) {
            item_.clear(); // an empty list
            return;
        }
        string row;
        try {
            row = parse(item_).dump();
        } catch (const std::runtime_error&) {
            readable_ = false;
            return;
        }
        item_.clear();
        if (!filled_) {
            rest_ += std::to_string(lists_++);
            filled_ = true;
        }
        keep_(lists_ - 1, row);
    }
    explicit WarningText(const Keep& keep) : keep_(keep) {}

    void take(string_view piece) {
        for (const char c : piece) {
            if (quoted_) {
                quoted_ = escaped_ || c != '"';
                escaped_ = !escaped_ && c == '\\';
            } else if (c == '"') {
                quoted_ = true;
            } else if (c == '[' || c == '{') {
                // The array of all warnings, one warning, its arguments, a list in them.
                if (++depth_ == 4 && c == '[') {
                    rest_ += c;
                    listed_ = true;
                    filled_ = false;
                    continue;
                }
            } else if (listed_ && depth_ == 4 && (c == ',' || c == ']' || c == '}')) {
                end_item(c != ',');
                if (!readable_) return;
                if (c == ',') continue;
                listed_ = false;
                --depth_;
            } else if (c == ']' || c == '}') {
                --depth_;
            }
            (listed_ ? item_ : rest_) += c;
        }
    }
    // The library calls this, and no exception may cross it.
    static int piece(void* reader, const char* text, std::uint64_t size) noexcept {
        auto& self = *static_cast<WarningText*>(reader);
        try {
            self.take({text, static_cast<std::size_t>(size)});
        } catch (...) {
            self.fault_ = std::current_exception();
        }
        return self.fault_ || !self.readable_ ? 1 : 0;
    }
public:
    // The text that the run has now. `keep` gets every row of a list in it.
    static WarningText read(const Run& run, const Keep& keep) {
        if (auto write = PF_BATCH_OPTION(run.lib, strategy_write_run_warnings_v1)) {
            WarningText text(keep);
            const int status = write(run.state, piece, &text);
            if (text.fault_) std::rethrow_exception(text.fault_);
            if (status != -1) return text;
            // The engine could not read its file. The function below says so from now on.
        }
        WarningText text(keep);
        if (auto get = PF_BATCH_OPTION(run.lib, strategy_get_run_warnings))
            if (const auto* whole = get(run.state)) text.take(whole);
        return text;
    }
    // The warnings as the report has them. A line feed holds the place of each list, and
    // `lists` gets their numbers in the order of the places.
    Value warnings(vector<std::size_t>& lists) const {
        Value result = array(), raw;
        try {
            if (readable_) raw = parse(rest_);
        } catch (const std::runtime_error&) {} // The reference ignores malformed optional warnings.
        if (raw.kind == Value::Kind::Array) for (auto& w : raw.items) {
            if (w.get("args").kind != Value::Kind::Object || w.get("code").kind != Value::Kind::String) continue;
            for (auto& list : w["args"].items) {
                if (list.kind != Value::Kind::Array || list.items.empty()) continue;
                auto& place = list.items.front().value;
                lists.push_back(std::stoul(place));
                place = "\n";
            }
            result.items.push_back(object({{"args",w.at("args")},{"code",w.at("code")}}));
        }
        return result;
    }
};
// Without a directory the run may make no file, so the engine reads the rows again.
Column warning_column(const Run& run, const string& directory, std::size_t list) {
    if (!directory.empty()) return Column(directory);
    return Column([&run, list](const std::function<void(string_view)>& take) {
        WarningText::read(run, [&](std::size_t number, const string& row) { if (number == list) take(row); });
    });
}
// The engine's warnings, and behind them those of the files beside the chart.
Value run_warnings(const Run& run, const string& directory, vector<Column>& lists, const vector<Value>& of_files) {
    vector<Column> columns;
    vector<std::size_t> places;
    auto result = WarningText::read(run, [&](std::size_t list, const string& row) {
        if (list == columns.size()) columns.push_back(warning_column(run, directory, list));
        columns[list].append(row);
    }).warnings(places);
    for (const auto list : places) {
        lists.push_back(std::move(columns[list]));
        lists.back().rewind();
    }
    result.items.insert(result.items.end(), of_files.begin(), of_files.end());
    return result;
}
// The warnings without which somebody takes wrong figures for right ones. They stand first on the screen and, each as
// the whole sentence of its hint, ahead of the figures in the report. docker/run_json.py has the same list.
bool comes_first(const Value& warning) {
    return warning.at("code").value == "session_cut_at_midnight"
        && warning.at("args").get("hint").kind == Value::Kind::String;
}
// The warnings that a day or its hours are wrong or were not told, that closes without a number of their own
// close less than a C++ program asks for, that the account counts another currency 1 to 1, that it can't pay
// for entries, that entries are smaller than the symbol's smallest quantity, and that the run counts prices in a
// step that nobody told or that doesn't fit them. The screen has them, too, in the engine's own words
// (docs/pages/report-schema.md). docker/run_json.py has the same list.
// `lists`: those of all these warnings, one after the other. `first`: say those that come first, or else the others.
void say_day_warnings(const Value& warnings, vector<Column>& lists, bool first) {
    std::size_t next = 0;
    for (const auto& warning : warnings.items) {
        const auto& code = warning.at("code").value;
        const auto& args = warning.at("args");
        const auto place = next;
        for (const auto& fact : args.items) next += fact.kind == Value::Kind::Array && !fact.items.empty();
        if ((code != "account_currency_rate_missing"
             && code != "bars_on_unlisted_day" && code != "bars_on_unnamed_day" && code != "bars_outside_named_hours"
             && code != "bars_stamped_at_their_end" && code != "bars_stamped_on_another_date"
             && code != "chart_bars_stamped_ahead"
             && code != "closes_count_as_one" && code != "closing_print_before_day_off"
             && code != "dates_named_by_day_session" && code != "days_cut_elsewhere"
             && code != "days_missing_in_daily_file" && code != "days_off_not_named"
             && code != "days_stamped_at_a_close" && code != "days_without_last_bar"
             && code != "entries_below_smallest_quantity" && code != "entries_not_paid_for"
             && code != "entry_served_by_earlier_close" && code != "filled_rows_on_days_off"
             && code != "exchange_bars_stamped_at_a_close" && code != "file_refused_before"
             && code != "holidays_counted_as_days"
             && code != "listed_days_begin_late" && code != "listed_days_end_early"
             && code != "no_bars_outside_regular_hours"
             && code != "other_symbol_beside_daily_bars" && code != "other_symbol_beside_unlisted_day"
             && code != "other_symbol_stamped_early" && code != "other_symbol_stamped_late"
             && code != "price_step_not_given" && code != "price_step_too_coarse"
             && code != "session_cut_at_midnight" && code != "untold_days_without_bars"
             && code != "weekday_without_bars_counted" && code != "whole_session_on_day_off")
            || args.get("hint").kind != Value::Kind::String || comes_first(warning) != first) continue;
        // The report tells of every entry that wasn't paid for. The screen does only where most of them weren't.
        if (code == "entries_not_paid_for"
            && args.at("entries").integer() <= args.at("of_entries").integer() / 2) continue;
        string facts;
        for (std::size_t i = 0; i < args.items.size(); ++i) {
            const auto& fact = args.items[i];
            const bool words = fact.kind == Value::Kind::String,
                       days = args.keys[i] == "dates_in_doubt" && fact.kind == Value::Kind::Array;
            if (args.keys[i] == "hint" || (!words && !days && fact.kind != Value::Kind::Number)) continue;
            facts += facts.empty() ? " (" : ", ";
            if (days) {
                // As it can be put into the file for --syminfo.
                facts += "\"dates_in_doubt\": [";
                if (!fact.items.empty()) lists[place].publish([&](string_view rows) { facts += rows; });
                facts += ']';
                continue;
            }
            const auto shown = fact.dump();
            facts += args.keys[i] + ": " + (words ? shown.substr(1, shown.size() - 2) : shown);
        }
        if (!facts.empty()) facts += ')';
        try {
            write_all(2, "warning: " + code + ": " + args.at("hint").value + facts + "\n");
        } catch (const std::runtime_error&) {} // a closed screen does not end the run
    }
}
// What the converter warns of in the script, as the file has it. Whoever converted the script has shown it by then.
// A file with something else in it ends no run: the screen says so, in the words of docker/run_json.py.
Value converter_warnings(const string& path) {
    if (path.empty()) return array();
    try {
        auto given = parse(read_file(path));
        bool fits = given.kind == Value::Kind::Array;
        for (const auto& warning : given.items) {
            const auto text = [&](const char* name) { return warning.get(name).kind == Value::Kind::String; };
            fits = fits && text("code") && warning.get("line").integral() && warning.get("column").integral()
                && text("message") && (text("hint") || warning.get("hint").null());
        }
        check(fits, "not a list of the converter's warnings");
        return given;
    } catch (const std::runtime_error&) {
        try {
            write_all(2, "warning: the report lacks what the converter warns of: --converter-warnings " + path
                         + " holds no such list\n");
        } catch (const std::runtime_error&) {} // a closed screen does not end the run
        return array();
    }
}
Value diagnostics(const Options& o, const Inputs& inputs, const Run& run, const Rows& rows, const Value& samples,
                  const string& directory) {
    const auto& chart = inputs.chart;
    const auto& r = run.report;
    auto d = object({{"input_bars_processed",r.input_bars_processed},
        {"script_bars_processed",r.script_bars_processed},{"magnifier_sub_bars_total",r.magnifier_sub_bars_total},
        {"magnifier_sample_ticks_total",r.magnifier_sample_ticks_total},
        {"bar_magnifier_enabled",bool(r.bar_magnifier_enabled)}});
    if (auto limits = list_limits(o, run); !limits.null()) d["list_limits"] = std::move(limits);
    if (!inputs.ignored_names.null()) d["syminfo_metadata_ignored"] = inputs.ignored_names;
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
    if (auto warnings = run_warnings(run, directory, rows.report.warnings, inputs.warnings); !warnings.items.empty()) {
        for (const bool first : {true, false}) say_day_warnings(warnings, rows.report.warnings, first);
        // Where many prices lie between two steps, the first of them has its old place in the report, too.
        for (const auto& warning : warnings.items) {
            const auto& code = warning.at("code").value;
            if (code != "price_step_not_given" && code != "price_step_too_coarse") continue;
            if (const auto& found = warning.at("args").at("found"); found.has("price"))
                d[code] = object({{"price_step",found.at("price_step")},{"price",found.at("price")},
                                  {"time_ms",found.at("time_ms")}});
        }
        d["warnings"] = std::move(warnings);
    }
    if (auto told = converter_warnings(o.converter_warnings); !told.items.empty())
        d["converter_warnings"] = std::move(told);
    // What the reader has to know about the chart, in plain words.
    if (chart.count && std::all_of(chart.data(), chart.data() + chart.count,
                                   [](const pf_bar_t& bar) { return std::isnan(bar.volume); }))
        d["notes"] = array({"the chart's file has no volume; volume is na on every bar. "
                            "TradingView writes it only when the volume is shown on the chart."});
    // The screen has these, too.
    const auto note = [&](const string& words) {
        if (words.empty()) return;
        if (!d.has("notes")) d["notes"] = array();
        d["notes"].items.emplace_back(words);
        try {
            write_all(2, "warning: " + words + "\n");
        } catch (const std::runtime_error&) {} // a closed screen does not end the run
    };
    for (const auto& words : inputs.notes) note(words);
    if (chart.count && !inputs.market.null()) {
        note(runner::days_off_missing(o.market, inputs.market.at("days_off").value,
            inputs.market.at("days_off_until").value, inputs.info.get("session").value,
            chart.data()[chart.count - 1].timestamp));
        // The engine warns where the bars are those of the market's other profile.
        const string code = inputs.sister.extended ? "no_bars_outside_regular_hours" : "bars_outside_named_hours";
        const auto& warnings = d.get("warnings").items;
        const bool shown = std::any_of(warnings.begin(), warnings.end(),
                                       [&](const Value& warning) { return warning.at("code").value == code; });
        note(runner::sister_fits(inputs.sister, r.script_tf_seconds >= 86'400, shown));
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

Value output_value(const Value& v, const Value& encoding) {
    if (v.null()) return Value{};
    if (encoding.value == "rgba-u32") return Value(static_cast<int64_t>(v.numeric()));
    return Value(v.numeric());
}
// Every list has a file. A run with many series needs more of them than a
// process may open by default.
void allow_files(std::size_t lists) {
    struct rlimit limit{};
    const rlim_t wanted = lists + 256;
    if (::getrlimit(RLIMIT_NOFILE, &limit) || limit.rlim_cur >= wanted) return;
    limit.rlim_cur = std::min(wanted, limit.rlim_max);
    ::setrlimit(RLIMIT_NOFILE, &limit);
}
} // namespace

Outputs::Outputs(const Run& run, const string& directory, bool lists)
    : run_(run), lists_(lists), directory_(directory), opens_(directory), closes_(directory), events_(directory) {
    try {
        const auto manifest = PF_BATCH_API(run.lib,strategy_outputs_manifest);
        char error[512]{};
        std::size_t size{};
        manifest(run.state,nullptr,0,&size,error,sizeof error);
        string raw(size,'\0');
        check(size && !manifest(run.state,raw.data(),size,&size,error,sizeof error) &&
              size && size <= raw.size(), "invalid output manifest");
        raw.resize(size-1);
        const auto doc = parse(raw);
        document_ = object({{"schema_version","pineforge-outputs/v1"},
            {"message_format",doc.has("message_format") ? doc.at("message_format") : Value("pineforge/v1")},
            {"manifest_sha256",sha(raw)},{"manifest",doc}});
        if (!lists) return;
        auto entries = doc.get("series").items;
        std::stable_sort(entries.begin(),entries.end(),[](const Value& a,const Value& b) {
            return a.at("slot").integer() < b.at("slot").integer();
        });
        if (!directory.empty()) allow_files(entries.size());
        for (auto& entry : entries) {
            const auto slot = entry.at("slot").integer();
            series_.push_back({std::move(entry),slot,Column(directory)});
        }
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) { fault_ = std::current_exception(); }
}

void Outputs::read(char tag, Value&& row) {
    if (tag == 'K') {
        check(record_.null(), "duplicate output constants");
        record_ = std::move(row);
    } else if (tag == 'O') check(row.at("row").integer() == rows_++, "output row mismatch");
    if (!lists_ || fault_) return;
    try {
        if (tag == 'V') event(row);
        if (tag == 'O') {
            opens_.append(row.at("open_ms").dump());
            closes_.append(row.at("close_ms").dump());
            for (auto& s : series_)
                s.values.append(output_value(row.items.at(3+s.slot),s.entry.get("encoding")).dump());
        }
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) { fault_ = std::current_exception(); }
}

vector<pf_report_list_v1> Outputs::lists(string& places) const {
    vector<pf_report_list_v1> lists;
    const auto ask = [&](int64_t value, bool whole) {
        lists.push_back({static_cast<std::uint32_t>(value), whole, nullptr, 0, 0});
    };
    if (lists_) {
        ask(1,false);
        ask(2,false);
        for (const auto& s : series_) ask(3+s.slot,s.entry.get("encoding").value == "rgba-u32");
    } else ask(0,false); // the rows are only counted
    const auto room = std::max<std::size_t>(64*1024/lists.size(),64);
    places.resize(room*lists.size());
    for (std::size_t i = 0; i < lists.size(); ++i) {
        lists[i].text = places.data()+i*room;
        lists[i].text_room = room;
    }
    return lists;
}

void Outputs::take(const vector<pf_report_list_v1>& lists, std::uint64_t rows) {
    rows_ += static_cast<int64_t>(rows);
    if (!rows || !lists_ || fault_) return;
    auto list = lists.begin();
    const auto append = [&](Column& column) {
        column.append_rows({list->text,list->text_size},rows);
        ++list;
    };
    append(opens_);
    append(closes_);
    for (auto& s : series_) append(s.values);
}

void Outputs::restart() {
    rows_ = 0;
    record_ = Value{};
    fault_ = nullptr;
    for (auto* list : {&opens_,&closes_,&events_}) *list = Column(directory_);
    for (auto& s : series_) s.values = Column(directory_);
}

void Outputs::event(const Value& event) {
    const auto& outputs = document_.at("manifest").get("outputs").items;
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
    events_.append(item.dump());
}

void Outputs::finish() {
    if (document_.null()) std::rethrow_exception(fault_);
    const auto& lib = run_.lib;
    const auto state = run_.state;
    const auto& doc = document_.at("manifest");
    auto timestamp = [](int64_t t) { return t == INT64_MIN ? Value{} : Value(t); };
    const bool streamed = !record_.null();
    auto append_constant = [&](const Value& v) {
        Value encoding;
        for (const auto& e : doc.get("constants").items)
            if (e.at("index").integer() == static_cast<int64_t>(constants_.items.size())) encoding = e.get("encoding");
        constants_.items.push_back(output_value(v,encoding));
    };
    if (streamed) {
        for (const auto& v : record_.items) append_constant(v);
    } else {
        auto copy = PF_BATCH_API(lib,strategy_outputs_constants_copy);
        int count = copy(state,nullptr,0);
        check(count >= 0,"missing output constants");
        vector<double> values(count);
        check(!count || copy(state,values.data(),count) == count,"incomplete output constants");
        for (double d : values) append_constant(reported(d));
    }
    for (const auto& e : doc.get("outputs").items) {
        if (e.get("kind").value != "hline") continue;
        const auto& k = e.get("price").get("constant");
        Value price;
        if (k.integral() && k.integer() >= 0 && static_cast<std::size_t>(k.integer()) < constants_.items.size())
            price = constants_.items[k.integer()];
        lines_.items.push_back(object({{"output",e.at("id")},{"price",price}}));
    }
    if (!lists_) return;
    // Without a sink the library still has the rows. They come in pieces.
    const auto n = streamed ? 0 : PF_BATCH_API(lib,strategy_outputs_bars_len)(state);
    const auto pieces = [&](auto&& read) {
        for (int64_t offset = 0; offset < n; offset += 4096) read(offset,std::min<int64_t>(4096,n-offset));
    };
    pieces([&](int64_t offset, int64_t count) {
        int64_t open[4096], close[4096], got = 0;
        check(!PF_BATCH_API(lib,strategy_outputs_bar_times_copy)(state,offset,open,close,count,&got) &&
              got == count, "output time read failed");
        for (int64_t i = 0; i < got; ++i) {
            opens_.append(timestamp(open[i]).dump());
            closes_.append(timestamp(close[i]).dump());
        }
    });
    int slots = PF_BATCH_API(lib,strategy_outputs_series_count)(state);
    for (auto& s : series_) {
        check(s.slot >= 0 && s.slot < slots,"invalid output slot");
        pieces([&](int64_t offset, int64_t count) {
            double buffer[4096];
            int64_t got = 0;
            check(!PF_BATCH_API(lib,strategy_outputs_series_copy)(state,static_cast<int>(s.slot),offset,
                  buffer,count,&got) && got == count, "output series read failed");
            for (int64_t i = 0; i < got; ++i)
                s.values.append(output_value(reported(buffer[i]),s.entry.get("encoding")).dump());
        });
        s.entry.at("output"); // refuses a series without one
    }
    if (fault_) std::rethrow_exception(fault_);
    const int count = streamed ? 0 : PF_BATCH_API(lib,strategy_outputs_events_len)(state);
    for (int i = 0; i < count; ++i) {
        pf_output_event_v1_t e{};
        check(!PF_BATCH_API(lib,strategy_outputs_event_get)(state,i,&e,sizeof e),"output event read failed");
        event(object({{"sequence",e.sequence},{"output_index",e.output_index},{"bar_index",e.bar_index},
            {"bar_open_ms",timestamp(e.bar_open_ms)},{"bar_close_ms",timestamp(e.bar_close_ms)},
            {"ordinal_in_bar",e.ordinal_in_bar},{"phase",e.phase},{"value",reported(e.value)},
            {"message",e.message ? Value(e.message) : Value{}}}));
    }
    for (auto* list : {&opens_,&closes_,&events_}) list->rewind();
    for (auto& s : series_) s.values.rewind();
}

void Outputs::write(Report& report) {
    const auto text = [&](const string& s) { report.tail() += s; };
    const auto list = [&](Column& column) { report.lists.emplace_back(std::move(column),""); };
    // An object without its last brace, so that a list can follow.
    const auto open = [](const Value& v) { auto s = v.dump(); s.pop_back(); return s; };
    text(",\"outputs\":" + open(document_));
    if (lists_) {
        text(",\"bars\":{\"open_ms\":[");
        list(opens_);
        text("],\"close_ms\":[");
        list(closes_);
        text("]},\"series\":[");
        for (auto& s : series_) {
            text((&s == &series_.front() ? "" : ",") +
                 open(object({{"slot",s.slot},{"output",s.entry.at("output")}})) + ",\"values\":[");
            list(s.values);
            text("]}");
        }
        text("]");
    }
    text(",\"constants\":" + constants_.dump() + ",\"hlines\":" + lines_.dump());
    if (lists_) {
        text(",\"events\":[");
        list(events_);
        text("]");
    }
    text("}");
}

Value Rows::summary(const pf_report_t& r) const {
    return object({{"total_trades",closed},{"wins",wins},{"losses",losses},
        {"win_rate_pct",round4(closed ? double(wins)/closed*100.0 : 0.0)},
        {"net_pnl",reported(r.net_profit)},{"avg_trade",reported(closed ? r.net_profit/closed : 0.0)},
        // Without a closed trade there is no best and no worst one.
        {"best_trade",closed ? reported(best) : Value{}},{"worst_trade",closed ? reported(worst) : Value{}},
        {"max_drawdown",reported(drawdown)},{"bars_processed",r.input_bars_processed}});
}

Report assemble(const Options& o, const Inputs& inputs, const Run& run, double elapsed,
                const Value& samples, Phases& phases) {
    const auto& b = inputs.chart;
    const auto first = o.selected ? inputs.window.at("feed").at("first_data_ms") : Value(b.data()[0].timestamp);
    const auto last = o.selected ? inputs.window.at("feed").at("last_data_ms") : Value(b.data()[b.count-1].timestamp);
    const auto bars = o.selected ? inputs.window.at("counts").at("fed_input_bars") : Value(b.count);
    const auto input = object({{"ohlcv",o.chart},{"bars",bars},{"first_ts",first},{"last_ts",last},
        {"first_time",first.null() ? Value{} : Value(utc(first.integer()))},
        {"last_time",last.null() ? Value{} : Value(utc(last.integer()))}});
    const auto applied = runtime(o, inputs, run);
    const string directory = o.sink_fd >= 0 || o.jailed ? "" : o.directory;
    Report result(directory);
    std::unique_ptr<Replay> replay;
    if (o.replay) replay = std::make_unique<Replay>(o.directory);
    std::optional<Outputs> outputs;
    if (o.outputs) {
        const bool lists = o.sink.empty() && o.sink_fd < 0;
        outputs.emplace(run, lists ? directory : "", lists);
    }
    Rows rows(result, replay.get(), outputs ? &*outputs : nullptr);
    rows.load(run.capture, o, run.lib, run.state, run.report);
    result.closed = rows.closed;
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
    auto found = diagnostics(o,inputs,run,rows,samples,directory);
    for (const auto& warning : found.get("warnings").items) {
        if (!comes_first(warning)) continue;
        if (!doc.has("read_first")) doc["read_first"] = array();
        doc["read_first"].items.push_back(warning.at("args").at("hint"));
    }
    doc["summary"] = rows.summary(run.report);
    doc["diagnostics"] = std::move(found);
    if (outputs) outputs->finish();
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
    if (outputs) outputs->write(result);
    result.tail() += ",\"fingerprint\":" + fp.dump() + "}\n";
    return result;
}
} // namespace pineforge::batch
