// SPDX-License-Identifier: Apache-2.0
#include "batch.hpp"
#include "currency_rates.hpp"
#include "symbol_file.hpp"
#include "../src/timezone.hpp"
#include "../src/trading_day.hpp"
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_ticker_id.hpp>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <tuple>

namespace pineforge::batch {
namespace fs = std::filesystem;
using runner::CurrencyPair;
using runner::currency_pairs;

string timeframe(string frame) {
    const bool suffix = !frame.empty() && string_view("DWMS").find(frame.back()) != string_view::npos;
    if (suffix && frame.size() == 1) frame.insert(0, "1");
    const auto digits = string_view(frame).substr(0, frame.size() - suffix);
    if (digits.empty() || frame.size() > 5 || digits.front() == '0' ||
        digits.find_first_not_of("0123456789") != digits.npos)
        throw FeedInputError("invalid timeframe", "timeframe_invalid");
    return frame;
}

string as_pathlib(const string& path) {
    fs::path result;
    for (const auto& part : fs::path(path)) if (part != "." && !part.empty()) result /= part;
    return result.string();
}
static bool is_name(const Value& v) {
    return v.kind == Value::Kind::String && !v.value.empty() && v.value.find('\0') == string::npos;
}
static fs::path relative_to_index(const Options& o, const Value& name) {
    if (!is_name(name)) throw FeedInputError("invalid feed path", "feed_path_invalid");
    return fs::path(o.index).parent_path() / fs::path(name.value);
}

static Failure feed_error(const string& message, const char* reason) {
    return Failure("--symbol-feeds: " + message, "symbol_feeds_refused", object({{"reason",reason}}));
}

void resolve_chart(Options& o, Inputs& in) {
    if (!o.index.empty()) {
        const auto raw = read_file(o.index);
        try {
            in.index = parse(raw, true);
        } catch (const std::runtime_error&) {
            // Only a duplicate key can parse when the uniqueness check is relaxed.
            if (parse(raw).has("own_feeds"))
                throw feed_error("duplicate key in index", "index_duplicate_key");
            throw;
        }
        if (in.index.has("own_feeds") && in.index.get("symbols").kind != Value::Kind::Object)
            throw feed_error("the index must contain a symbols object", "index_shape");
        check(in.index.at("symbols").kind == Value::Kind::Object, "invalid feed index");
        if (in.index.has("chart")) {
            if (o.chart_bars)
                throw Failure("error: --chart-bars requires exactly one chart source", "run_request_invalid",
                              object({{"option","arguments"}}), 2);
            const auto& chart = in.index.at("chart");
            check(chart.keys.size() == 3 && chart.at("symbol").kind == Value::Kind::String &&
                  chart.at("tf").kind == Value::Kind::String, "invalid chart index");
            timeframe(chart.at("tf").value);
            auto path = relative_to_index(o, chart.at("file"));
            check(path.extension() == ".bin", "index chart requires binary bars");
            if (!o.chart.empty() && (!o.binary || !fs::equivalent(path, o.chart)))
                throw Failure("error: --ohlcv requires exactly one chart source", "run_request_invalid",
                              object({{"option","ohlcv"}}));
            if (o.chart.empty()) o.chart = path.string();
            o.binary = true;
        }
    }
    // A plan without a chart counts no bars for it.
    if (o.chart.empty() && !o.memory_plan) {
        std::fputs("pineforge-run: unsupported mode: missing --ohlcv\n", stderr);
        throw Failure("missing --ohlcv", "run_request_invalid", object({{"option","ohlcv"}}), 2);
    }
    o.chart = as_pathlib(o.chart);
}

namespace {
const Value& unwrap(const Value& doc) {
    const auto& info = doc.has("syminfo") ? doc.at("syminfo") : doc;
    check(info.kind == Value::Kind::Object, "expected syminfo object");
    return info;
}
void validate_key(const string& key, std::size_t limit = 256) {
    std::size_t n = 0;
    for (unsigned char c : key) {
        if (c < 32) throw std::runtime_error("invalid symbol text");
        n += (c & 0xc0) != 0x80;
    }
    check(n > 0 && n <= limit, "invalid symbol length");
}
// The hours that "regular" and "extended" stand for.
bool session_word_hours(const string& key) {
    return key == "regular_hours" || key == "extended_hours";
}
// The texts and numbers of another symbol's record that have a rule of their own there.
const vector<string>& checked_facts() {
    static const vector<string> names{canonical_key, "type", "timezone", "country", "session", "currency",
                                      "regular_hours", "extended_hours", "pro_name", "mintick",
                                      "pointvalue"};
    return names;
}
Value facts(const Value& doc) {
    auto out = object();
    if (doc.null()) return out;
    const auto& info = unwrap(doc);
    const auto& checked = checked_facts();
    for (const auto& key : checked) {
        const auto& v = info.get(key);
        if (v.null() || (v.kind == Value::Kind::String && v.value.empty())) continue;
        if (key == "mintick" || key == "pointvalue") {
            check(v.numeric() > 0, "invalid numeric fact");
            out[key] = v.numeric();
        } else {
            check(v.kind == Value::Kind::String, "invalid text fact");
            // Hours may name many early closes.
            validate_key(v.value, (key == "session" || session_word_hours(key)) ? 65536 : 256);
            out[key == canonical_key ? "canonical" : key] = v;
        }
    }
    sessions(info, [&](const string& key, int date, const char* session) {
        if (!out.has(key)) out[key] = array();
        out[key].items.emplace_back(std::to_string(date) + (session ? "=" + string(session) : ""));
    });
    Value::Places places;
    // The chart's record can list its trading days one by one. For another symbol these names set nothing, and
    // thousands of them would hold the strategy up. So they stay here, and note_ignored_names() tells of them.
    // Whether a market trades at 0 is asked of its file alone.
    const auto add = [&](const string& key, const Value& v) {
        if (key.rfind("symbol_calendar_", 0) != 0 && key != "trades_at_zero") out.insert(key, v, false, places);
    };
    other_fields(info, checked, add);
    other_fields(info.get("syminfo_metadata"), checked, add);
    return out;
}
} // namespace

void load_info(const Options& o, Inputs& in) {
    if (!o.info.empty()) in.info = read_symbol_file(o.info);
    if (o.market.empty()) return;
    // From here on a market profile was chosen. It has the facts that the user leaves open.
    if (in.info.null()) in.info = object();
    auto profile = market_profile(o.market, in.info);
    add_facts(in.info, profile.facts);
    in.market = std::move(profile.told);
    in.sister = std::move(profile.sister);
}
void judge_chart(const Options& o, Inputs& in) {
    if (in.chart.odd.zero.count && in.info.null()) load_info(o, in);
    judge_rows(in.chart, Whose::Chart, o.chart, {}, read_trades_at_zero(in.info));
}
// The same for a file beside the chart, whose words go into the report.
static void judge_feed(Inputs& in, const Feed& feed, Whose whose, const string& path, const string& name,
                       bool at_zero) {
    for (auto& words : judge_rows(feed.bars, whose, path, name + ' ' + feed.frame, at_zero))
        in.notes.push_back(std::move(words));
}

static void load_feed(const Options& o, const Inputs& in, const string& frame, const fs::path& file,
                      vector<Feed>& feeds, Value& records, std::unique_ptr<Columns> extras = {}) {
    const bool binary = file.extension() == ".bin";
    if (binary && extras) extras->find({}, 0); // refuses them: a binary file holds bars alone
    auto b = load_bars(file.string(), binary, o.verify, in.rows_of(file.string()), frame, false, extras.get(), {},
                       &feeds == &in.own_feeds);
    auto record = object({{"bars",b.count},{"source_values_sha256",b.digest}});
    if (b.count) {
        record["first_ts"] = b.data()[0].timestamp;
        record["last_ts"] = b.data()[b.count-1].timestamp;
    }
    if (extras) {
        auto names = array();
        for (const auto& name : extras->names) names.items.emplace_back(name);
        record["extras"] = std::move(names);
        record["source_file_sha256"] = b.raw_digest;
    }
    records[frame] = std::move(record);
    feeds.push_back({frame, std::move(b), std::move(extras)});
}

// Says it of each file of the exchange's own bars that version 2.0.2 refused, because one of them closes behind the
// opening of the next one, and that a run reads today (validate_feed). A week behind a day off, a month that begins on
// its first trading day and a day behind an evening are right so. But bars that are cut or dated by another clock than
// the market's, or stamped where they end, look the same. refused_before in docker/pf_bars.py has the same words for
// run_json.py.
static void tell_refused_before(Inputs& in, const Feed& feed) {
    const auto& bars = feed.bars;
    if (!bars.misfit) return;
    const auto* const row = bars.data() + bars.misfit - 1;
    const string refused = "Version 2.0.2 refused this file, because bar " + std::to_string(bars.misfit)
        + odd_row_time(row->timestamp);
    auto args = object({{"bar",bars.misfit}});
    if (bars.ends()[bars.misfit - 1] <= row->timestamp) {
        args["hint"] = refused + " doesn't close behind its own opening. The run reads it now and doesn't go by the "
            "times at which the bars of this file close. Put the right ones into the column time_close, or take that "
            "column out";
    } else {
        const auto next = row[1].timestamp;
        args["hint"] = refused + " closes behind the opening of the next one" + odd_row_time(next) + ". The run reads "
            "it now. If its bars are cut or dated by another clock than the market's, or stamped where they end, a "
            "request can show one a bar too early or too late: compare a few of them with the chart, and stamp each "
            "bar at its opening, a week or a month at that of its first trading day. If they are right, a column "
            "time_close with the time at which each of them closes ends this warning";
        args["next_ms"] = next;
    }
    args["time_ms"] = row->timestamp;
    args["timeframe"] = feed.frame;
    in.warnings.push_back(object({{"args",std::move(args)},{"code","file_refused_before"}}));
}

// Refuses the exchange's own days of the chart if they look as in a file that a program has filled up with the days on
// which the market is closed, as ffill() in pandas does. Each of these rows is the bar in front once more, or one that
// is flat at its close. The run would take it for a trading day: an average of twenty days would have such rows in it,
// and a week would show the one before on its last bar.
//
// The rows say it themselves, because a day with trades has prices of its own. So a file with bars of weekends that
// have traded is never refused, whatever the hours name. One such row, as for a day off that somebody forgot, is no
// reason either. The same two days of the week have to repeat the bar in front of them in three of four weeks. Where
// nobody has told the hours it takes four weeks at least, more than half of the other days have to be new, and a row
// with a volume of its own is one like the others: a coin at a fixed price can repeat its prices, too.
//
// A row without a volume doesn't count if the run leaves it out by itself: the hours are told, and it is stamped with
// its date (internal::stands_for_no_day). Where nobody has told the hours, such rows can be right as well. An exchange
// that trades every day writes them for the days on which nobody has traded. So the run goes on and warns.
// filled_days in docker/pf_bars.py has the same rule and words for run_json.py.
static void judge_filled_days(Inputs& in, const Bars& days, const string& path) {
    const string &hours = in.info.get("session").value, &zone = in.info.get("timezone").value;
    std::set<char> named; // the days of the week in the hours; without any they mean Monday to Friday
    for (auto colon = hours.find(':'); colon != string::npos; colon = hours.find(':', colon + 1))
        for (auto at = colon + 1; at < hours.size() && '1' <= hours[at] && hours[at] <= '7'; ++at)
            named.insert(hours[at]);
    if (days.count < 7 || named.size() > 5 || hours.compare(0, 4, "24x7") == 0
        || in.info.get("type").value == "crypto") return;

    const auto* const rows = days.data();
    const auto repeats = [&](int at) {
        const auto &row = rows[at], &front = rows[at - 1];
        const auto has = [&row](double open, double high, double low, double close) {
            return row.open == open && row.high == high && row.low == low && row.close == close;
        };
        if (hours.empty() && row.volume > 0 && row.volume != front.volume) return false;
        return has(front.open, front.high, front.low, front.close)
            || has(front.close, front.close, front.close, front.close);
    };
    const auto clock_at = [&](int at) { // the exchange's clock, or that of UTC for its midnights
        std::tm clock{};
        const auto stamp = rows[at].timestamp;
        decompose_ms_local(stamp, stamp % 86'400'000 ? zone : string("UTC"), clock);
        return clock;
    };
    const auto stays = [&](int at) { // without a volume, although the hours are told
        const auto clock = clock_at(at);
        return !hours.empty() && (clock.tm_hour != 0 || clock.tm_min != 0);
    };
    // The number of a row's day from the first one on. Where the clocks change, the stamps move by an hour.
    const auto day = [rows](int at) { return (rows[at].timestamp - rows[0].timestamp + 43'200'000) / 86'400'000; };
    const auto weeks = (day(days.count - 1) + 1) / 7;
    // In how many of them the same two days are like that, or none if it is too seldom, and the first such row. `all`:
    // whether every row without a volume counts.
    const auto filled_in = [&](bool all) -> std::pair<int, int> {
        const auto counts = [&](int at) { return repeats(at) && (all || rows[at].volume > 0 || stays(at)); };
        struct Pair { int weeks = 0, news = 0; }; // how often, and how many of the four days in front are new
        std::array<Pair, 7> pairs; // by the day of the week of the second one
        for (int at = 6; at < days.count; ++at) {
            if (day(at) - day(at - 6) != 6 || !counts(at - 1) || !counts(at)) continue;
            auto& pair = pairs[static_cast<std::size_t>(day(at) % 7)];
            ++pair.weeks;
            for (int front = at - 5; front < at - 1; ++front) pair.news += !counts(front);
        }
        const int least = hours.empty() ? 4 : 1;
        for (const auto& pair : pairs) {
            if (pair.weeks < least || 4 * pair.weeks < 3 * weeks || pair.news <= 2 * pair.weeks) continue;
            int first = 1;
            while (!counts(first)) ++first;
            return {pair.weeks, first};
        }
        return {};
    };

    auto [found, first] = filled_in(false);
    if (!found && hours.empty()) {
        std::tie(found, first) = filled_in(true);
        if (!found) return;
        int count = 0;
        for (int at = 1; at < days.count; ++at) count += repeats(at);
        const auto clock = clock_at(first);
        char date[32] = "";
        std::strftime(date, sizeof date, "%Y-%m-%d", &clock);
        in.warnings.push_back(object({{"args", object({{"count",count},{"first_day",string(date)},
            {"hint","In " + std::to_string(found) + " of " + std::to_string(weeks) + " weeks the same two days of the "
                    "exchange's own daily bars only repeat the bar in front of them, as in a file that a program has "
                    "filled up. The run takes these rows for trading days. Leave them out if the market was closed "
                    "then. If it trades every day, say `session`: \"24x7\" in its facts"},
            {"timeframe","1D"}})},{"code","filled_rows_on_days_off"}}));
        return;
    }
    if (!found) return;
    const std::time_t seconds = rows[first].timestamp / 1000 - (rows[first].timestamp % 1000 < 0);
    std::tm calendar{};
    char when[64] = "";
    if (::gmtime_r(&seconds, &calendar)) std::strftime(when, sizeof when, "%A, %Y-%m-%d %H:%M UTC", &calendar);
    throw Failure((days.binary ? "binary bars: " : "--symbol-feeds: ") + path + ": the file has a bar for every day of "
                      "the calendar, and in " + std::to_string(found) + " of " + std::to_string(weeks)
                      + " weeks the same two days only repeat the bar in front of them, first bar "
                      + std::to_string(first + 1) + " (" + when + "), as in a file that a program has filled up. From "
                      "three of four weeks on the run refuses that, because it would take these rows for trading days. "
                      + (hours.empty() ? "" : "By its hours this market is closed then. ")
                      + "Leave out the rows of days on which the market was closed"
                      + (hours.empty() ? ". If it trades every day, say `session`: \"24x7\" in its facts" : ""),
                  "symbol_feeds_refused", object({{"reason","feed_close_time_invalid"}}));
}

static void load_own_feeds(const Options& o, const Value& table, Inputs& in) {
    auto& records = in.own_feed_record;
    records = object();
    vector<std::pair<string, fs::path>> files;
    try {
        // Check aliases before opening any file, so D and 1D cannot overwrite each other.
        for (const auto& name : table.keys) {
            auto frame = timeframe(name);
            if (!records.insert(frame, {}, true))
                throw feed_error("own_feeds: two feeds at timeframe " + frame, "duplicate_timeframe");
            files.emplace_back(frame, relative_to_index(o, table.at(name)));
        }
        const bool at_zero = read_trades_at_zero(in.info);
        for (const auto& [frame, file] : files) {
            load_feed(o, in, frame, file, in.own_feeds, records);
            judge_feed(in, in.own_feeds.back(), Whose::OwnDays, file.string(), "own_feeds", at_zero);
            tell_refused_before(in, in.own_feeds.back());
            if (frame == "1D") judge_filled_days(in, in.own_feeds.back().bars, file.string());
        }
    } catch (const FeedInputError& error) {
        throw feed_error("own_feeds: " + string(error.what()), error.reason);
    }
}

// What requests returned, each under the opening time of a chart bar.
static void load_recorded_series(const Options& o, const Value& list, Inputs& in) {
    const auto shape = feed_error("recorded must be an array of {\"key\": STR, \"file\": CSV}", "entry_shape");
    if (list.kind != Value::Kind::Array) throw shape;
    auto known = object();
    for (const auto& entry : list.items) {
        const auto& key = entry.get("key");
        if (entry.keys.size() != 2 || !is_name(key) || !is_name(entry.get("file"))) throw shape;
        if (!known.insert(key.value, {}, true))
            throw feed_error("recorded: two series for " + key.value, "index_duplicate_key");
    }
    for (const auto& entry : list.items) {
        const auto path = relative_to_index(o, entry.at("file"));
        in.recorded.push_back(load_recorded(entry.at("key").value, as_pathlib(path), in.rows_of(path.string())));
    }
}

// {TF: [COLUMN, ...]}, with each timeframe spelled as in the table of feeds.
static bool names_columns(const Value& extras, const Value& feeds) {
    if (extras.kind != Value::Kind::Object) return false;
    for (const auto& frame : extras.keys) {
        const auto& columns = extras.at(frame);
        if (!feeds.has(frame) || columns.kind != Value::Kind::Array ||
            !std::all_of(columns.items.begin(), columns.items.end(), is_name)) return false;
    }
    return true;
}

// Whether hours last all day, by their first window.
static bool lasts_all_day(const string& hours) {
    return hours.compare(0, 4, "24x7") == 0 || hours.compare(0, 9, "0000-2400") == 0
        || (hours.size() > 8 && hours.compare(0, 4, hours, 5, 4) == 0);
}

// How many of these days aren't stamped when the hours of their symbol open. The hours end the others in the engine
// (closes_by_hours).
static int days_beside_hours(const Bars& days, const string& hours, const string& zone) {
    if (zone.empty()) return days.count;
    int beside = 0;
    for (int i = 0; i < days.count; ++i) {
        const auto stamp = days.data()[i].timestamp;
        const auto day = internal::trading_day_at(stamp, zone, hours);
        beside += !day || day->opens != stamp;
    }
    return beside;
}

// How many weekends or other days off lie between these days.
static int days_off(const Bars& days) {
    int off = 0;
    for (int i = 1; i < days.count; ++i) off += days.data()[i].timestamp - days.ends()[i - 1] >= 86'400'000;
    return off;
}

// Names on standard error each file of another symbol's days, weeks or months that gives no closes of its own, although
// this market closes earlier (_tell_long_bars in docker/run_json.py).
static void tell_long_bars(const Instrument& one) {
    const auto& facts = one.facts;
    // The regular hours end a day that has early and late trading as well.
    const bool regular = facts.get("session_kind").value == "extended" && !facts.get("regular_hours").value.empty();
    const string& hours = facts.get(regular ? "regular_hours" : "session").value;
    if (lasts_all_day(hours)) return;
    for (const auto& feed : one.feeds) {
        const auto unit = feed.frame.back();
        const auto count = feed.bars.count;
        if (!count || (unit != 'D' && (hours.empty() || (unit != 'W' && unit != 'M')))
            || !lasts_as_its_frame(feed.bars, feed.frame)) continue;
        // Without hours the days tell whether this market closes at all.
        const int late = hours.empty() ? days_off(feed.bars) : feed.frame != "1D" ? count
            : days_beside_hours(feed.bars, hours, facts.get("timezone").value);
        if (int64_t{10} * late < count) continue;
        const int held = std::stoi(feed.frame);
        const string name = held > 1 ? "bar" : unit == 'D' ? "day" : unit == 'W' ? "week" : "month";
        const string length = unit == 'D' ? std::to_string(held * 24) + " hours"
            : unit == 'W' ? std::to_string(held * 7) + " days"
            : held > 1 ? std::to_string(held) + " whole months" : "a whole month";
        std::fprintf(stderr, "pineforge-run: %s %s: the file gives no earlier close, so each %s counts as %s long and "
            "can show a %s late. Put the time at which each bar closes into a column time_close, in Unix "
            "milliseconds.\n", one.key.c_str(), feed.frame.c_str(), name.c_str(), length.c_str(), name.c_str());
    }
}

void load_feeds(const Options& o, Inputs& in) {
    if (in.info.null()) load_info(o, in);
    const auto& symbols = in.index.get("symbols");
    if (o.feed_limit && symbols.keys.size() > static_cast<std::size_t>(o.feed_limit))
        throw Failure("--symbol-feeds: more than " + std::to_string(o.feed_limit) + " symbols",
                      "symbol_feeds_refused", object({{"reason","too_many_symbols"}}));
    std::size_t total = 0;
    auto count_feeds = [&](const Value& feeds) {
        total += feeds.keys.size();
        if (o.feed_limit && total > static_cast<std::size_t>(o.feed_limit))
            throw feed_error("more than " + std::to_string(o.feed_limit) + " feeds", "too_many_feeds");
    };
    if (in.index.has("recorded")) load_recorded_series(o, in.index.at("recorded"), in);
    if (in.index.has("own_feeds")) {
        const auto& own = in.index.at("own_feeds");
        if (own.kind != Value::Kind::Object)
            throw feed_error("own_feeds: feeds must be an object", "feeds_not_object");
        count_feeds(own);
        load_own_feeds(o, own, in);
    }
    if (symbols.keys.empty()) return;
    auto records = object();
    for (const auto& key : symbols.keys) {
        validate_key(key);
        const auto& entry = symbols.at(key);
        check(entry.kind == Value::Kind::Object, "invalid feed entry");
        for (const auto& field : entry.keys)
            check(field == "feeds" || field == "syminfo" || field == "extras", "unknown feed field");
        auto& instrument = in.instruments.emplace_back();
        instrument.key = key;
        auto record = entry.get("syminfo");
        const bool at_zero = read_trades_at_zero(record.has("syminfo") ? record["syminfo"] : record,
                                                 "--symbol-feeds: " + key + ": ");
        instrument.facts = facts(record);
        const auto& feeds = entry.get("feeds");
        check(!entry.has("feeds") || feeds.kind == Value::Kind::Object, "invalid feed table");
        count_feeds(feeds);
        const auto& wanted = entry.get("extras");
        if (entry.has("extras") && !names_columns(wanted, feeds))
            throw feed_error(key + ": extras must be {TF: [COLUMN, ...]}, each TF one of feeds", "entry_shape");
        auto rows = object();
        try {
            for (const auto& name : feeds.keys) {
                auto frame = timeframe(name);
                check(!rows.has(frame), "duplicate timeframe");
                const auto file = relative_to_index(o, feeds.at(name));
                std::unique_ptr<Columns> extras;
                if (const auto& names = wanted.get(name).items; !names.empty()) {
                    extras = std::make_unique<Columns>();
                    extras->where = "--symbol-feeds: feed " + key + "@" + frame + " (" + as_pathlib(file) + ")";
                    for (const auto& column : names) extras->names.push_back(column.value);
                }
                load_feed(o, in, frame, file, instrument.feeds, rows, std::move(extras));
                judge_feed(in, instrument.feeds.back(), Whose::Another, file.string(), key, at_zero);
            }
        } catch (const FeedInputError& error) {
            throw feed_error(key + ": " + error.what(), error.reason);
        }
        tell_long_bars(instrument);
        records[key] =object({{"facts",instrument.facts},{"feeds",rows}});
    }
    in.feed_record = object({{"canonicalization","pf-symbol-feed-barc-close-le-v1"},{"symbols",records}});
}

namespace {
[[noreturn]] void missing(const string& name, const string& key) {
    throw Failure("the strategy library has no " + name + ", so syminfo." + key + " cannot be applied",
                  "strategy_library_incompatible",object({{"reason","setter_missing"},{"missing",name}}));
}
bool present(const Value& v) {
    if (v.kind == Value::Kind::Bool) return v.yes();
    if (v.kind == Value::Kind::Number) return v.numeric() != 0;
    return !v.value.empty() || !v.items.empty();
}
string as_text(const Value& v) {
    if (v.kind == Value::Kind::Bool) return v.yes() ? "True" : "False";
    if (v.null()) return "None";
    if (v.kind == Value::Kind::String || v.kind == Value::Kind::Number) return v.value;
    const bool dict = v.kind == Value::Kind::Object;
    string s = dict ? "{" : "[";
    for (std::size_t i = 0; i < v.items.size(); ++i) {
        if (i) s += ", ";
        if (dict) s += "'" + v.keys[i] + "': ";
        const auto& item = v.items[i];
        if (item.kind == Value::Kind::String) s += "'" + item.value + "'";
        else s += as_text(item);
    }
    return s + (dict ? "}" : "]");
}
struct TickTable {
    vector<double> limits, ticks;
    string shown;
    explicit TickTable(const Value& source) {
        if (source.null()) return;
        auto refuse = [](const string& why) {
            throw Failure("syminfo.variable_tick_size " + why,"symbol_metadata_rejected",
                          object({{"field","price_tick_table"}}));
        };
        if (source.kind != Value::Kind::String)
            refuse("must be a string of numbers, got " + source.dump().substr(0,80));
        std::istringstream input(source.value);
        vector<string> tokens;
        for (string s; input >> s;) tokens.push_back(s);
        if (tokens.size() < 3 || tokens.size()%2 == 0)
            refuse("must hold a tick, then threshold and tick pairs (an odd count of at least 3 numbers), got "
                   + std::to_string(tokens.size()));
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            const auto& token = tokens[i];
            const auto dot = token.find('.');
            if (token.find_first_not_of("0123456789.") != string::npos || token.back() == '.' ||
                (dot != string::npos && token.find('.',dot+1) != string::npos))
                refuse("number " + std::to_string(i+1) + " is not a plain decimal number: " + token.substr(0,40));
            const auto d = as_number(token);
            if (!std::isfinite(d))
                refuse("number " + std::to_string(i+1) + " is out of range: " + token.substr(0,40));
            (i%2 ? limits : ticks).push_back(d);
            if (i) shown += ' ';
            shown += token;
        }
        for (std::size_t i = 0; i < ticks.size(); ++i)
            if (ticks[i] <= 0) refuse("tick " + std::to_string(i+1) + " must be positive, got " + tokens[2*i].substr(0,40));
        for (std::size_t i = 0; i < limits.size(); ++i) {
            auto name = "threshold " + std::to_string(i+1);
            if (limits[i] <= 0) refuse(name + " must be positive, got " + tokens[2*i+1].substr(0,40));
            if (i && limits[i] <= limits[i-1])
                refuse(name + " must be above threshold " + std::to_string(i) + ", got " +
                       tokens[2*i+1].substr(0,40) + " after " + tokens[2*i-1].substr(0,40));
        }
    }
};
// The record names the numbers of a pair by their hash, like the bars of a feed.
Value rates_record(const CurrencyPair& pair) {
    constexpr char prefix[] = "pineforge:account-currency-fx:i64-f64-le:v1";
    Sha256 hash;
    hash.update({prefix, sizeof prefix});
    for (std::size_t i = 0; i < pair.times.size(); ++i) {
        hash.update({reinterpret_cast<const char*>(&pair.times[i]), sizeof(int64_t)});
        hash.update({reinterpret_cast<const char*>(&pair.rates[i]), sizeof(double)});
    }
    return object({{"from",pair.from},{"to",pair.to},{"points",pair.times.size()},
                   {"effective_values_sha256",hash.hex_digest()}});
}

struct OptionalSetters {
    vector<string> names, exports;
    void note(const string& key, const string& symbol) {
        if (std::find(names.begin(),names.end(),key) == names.end()) names.push_back(key);
        if (std::find(exports.begin(),exports.end(),symbol) == exports.end()) exports.push_back(symbol);
    }
    static string join(const vector<string>& list) {
        string result;
        for (const auto& s : list) {
            if (!result.empty()) result += ", ";
            result += s;
        }
        return result;
    }
    void validate() const {
        if (names.empty()) return;
        const auto strict = env("PINEFORGE_STRICT_METADATA");
        if (strict == "1" || strict == "true" || strict == "yes" || strict == "on")
            throw Failure("syminfo key(s) the image cannot apply: " + join(names) +
                          "; missing optional export(s): " + join(exports) + "; use --runner ctypes",
                          "strategy_library_incompatible",object({{"reason","setter_missing"}}));
        write_all(2,"warning: --runner docker does not apply syminfo key(s): " + join(names)
                    + "; the results do not apply them.\n");
    }
};
} // namespace

// What the engine refuses in a list is left out here. The run gets it and says so.
MarketDays market_days(const Value& si) {
    MarketDays days;
    try {
        sessions(si, [&](const string&, int date, const char* hours) {
            if (!valid_session_date(date)) return;
            if (hours) days.corrections.push_back({date, hours});
            else days.holidays.push_back(date);
        });
    } catch (const std::runtime_error& e) { bad_info(e.what()); }
    std::map<string, double> numbers;
    other_fields(si, {}, [&](const string& key, const Value& v) {
        if (v.kind != Value::Kind::String) numbers[key] = v.numeric();
        else if (key == "type") days.type = v.value;
    });
    const auto& runner = si.get("_pineforge_runner_syminfo");
    if (runner.kind == Value::Kind::Object)
        for (const auto* type : {&runner.get("type"), &runner.get("strings").get("type")})
            if (present(*type)) days.type = as_text(*type);
    const auto& table = si.get("syminfo_metadata");
    for (std::size_t i = 0; i < table.keys.size(); ++i) {
        try { numbers[table.keys[i]] = as_number(table.items[i]); }
        catch (const std::runtime_error&) {}
    }
    const auto number = [&](const string& key) {
        const auto at = numbers.find(key);
        return at == numbers.end() || !std::isfinite(at->second) ? std::optional<int64_t>{} : std::llround(at->second);
    };
    auto& stamps = days.trading_days;
    const auto count = number("symbol_calendar_days").value_or(0);
    for (int64_t i = 0; i < count; ++i) {
        const auto open = number("symbol_calendar_open:" + std::to_string(i));
        const auto close = number("symbol_calendar_close:" + std::to_string(i));
        if (!open || !close || *open >= *close || (i && stamps.back() > *open)) {
            stamps.clear();
            break;
        }
        stamps.push_back(*open);
        stamps.push_back(*close);
    }
    return days;
}

static Value metadata(const Library& lib, pf_strategy_t state, const Inputs& in) {
    const auto& si = in.info;
    auto applied = object();
    if (si.null()) return applied;
    // No partial settings when a later field or missing optional export refuses.
    vector<std::function<void()>> calls, dates;
    OptionalSetters optional;
    auto meta = PF_BATCH_OPTION(lib, strategy_set_syminfo_metadata);
    // A record can have thousands of fields, such as a market's trading days one by one.
    Value::Places places;
    auto put = [&](const string& key, Value v) {
        calls.emplace_back([=] { meta(state,key.c_str(),v.numeric()); });
        applied.insert(key, std::move(v), false, places);
    };
    for (const string key : {"qty_step", "mincontract"}) {
        const auto& lot = si.get(key);
        if (lot.null()) continue;
        if (lot.kind != Value::Kind::Number || !(lot.numeric() > 0))
            throw Failure("syminfo." + key + " must be a positive finite number, got " +
                          lot.dump().substr(0,80), "lot_grid_rejected");
    }
    const auto& step = si.get("qty_step");
    const auto& minimum = si.get("mincontract");
    if (!step.null() || !minimum.null()) {
        if (!meta) missing("strategy_set_syminfo_metadata",step.null() ? "mincontract" : "qty_step");
        put("qty_step",(step.null() ? minimum : step).numeric());
        if (!minimum.null()) put("mincontract",minimum.numeric());
    }
    const auto& origin = si.get("series_origin_ms");
    if (!origin.null()) {
        if (!origin.integral() || origin.numeric() <= 0)
            bad_info("syminfo.series_origin_ms must be a positive JSON integer, got " + origin.dump().substr(0,80));
        if (!meta) missing("strategy_set_syminfo_metadata","series_origin_ms");
        put("series_origin_ms", origin);
    }
    TickTable table(si.get("variable_tick_size"));
    auto set_ticks = PF_BATCH_OPTION(lib,strategy_set_syminfo_tick_table);
    if (!table.ticks.empty() && !set_ticks) missing("strategy_set_syminfo_tick_table","variable_tick_size");
    try {
        sessions(si, [&](const string& key, int day, const char* session) {
            auto holiday = PF_BATCH_OPTION(lib,strategy_add_syminfo_session_holiday);
            auto correction = PF_BATCH_OPTION(lib,strategy_add_syminfo_session_correction);
            if (!session && !holiday) missing("strategy_add_syminfo_session_holiday",key);
            if (session && !correction) missing("strategy_add_syminfo_session_correction",key);
            dates.emplace_back([=] {
                if (session ? correction(state,day,session) : holiday(state,day))
                    throw Failure("the engine refused syminfo." + key + " date " + std::to_string(day),
                                  "symbol_metadata_rejected",object({{"field",key}}));
            });
            applied[key] = si.at(key);
        });
    } catch (const Failure&) { throw; }
    catch (const std::runtime_error& e) { bad_info(e.what()); }
    auto strings = PF_BATCH_OPTION(lib, strategy_set_syminfo_string);
    auto queue_string = [&](const string& key, const string& value) {
        calls.emplace_back([=] {
            if (strings(state,key.c_str(),value.c_str()) &&
                (key == "session_kind" || session_word_hours(key)))
                throw Failure("the engine refused syminfo." + key,"symbol_metadata_rejected",
                              object({{"field","session"}}));
        });
    };
    for (const string key : {"country", "session_kind", "regular_hours", "extended_hours",
                             canonical_key, "pro_name"}) {
        const auto& v = si.get(key);
        if (v.null() || (key != "session_kind" && !present(v))) continue;
        if (v.kind != Value::Kind::String || v.value.find('\0') != string::npos)
            bad_info("syminfo." + key + " must be text");
        if (key == "session_kind" && v.value != "regular" && v.value != "extended")
            bad_info("syminfo.session_kind must be regular or extended");
        if (!strings) missing("strategy_set_syminfo_string",key);
        queue_string(key,v.value);
        applied[key] = v;
    }
    other_fields(si, {"qty_step", "mincontract", "series_origin_ms", "variable_tick_size", "country",
                      "session_kind", "regular_hours", "extended_hours", canonical_key, "pro_name",
                      "mintick", "pointvalue", "timezone", "session", "trades_at_zero"},
                 [&](const string& key, const Value& v) {
        const bool text = v.kind == Value::Kind::String;
        if (text ? !strings : !meta) {
            optional.note(key, text ? "strategy_set_syminfo_string" : "strategy_set_syminfo_metadata");
        } else if (text) {
            queue_string(key,v.value);
            applied.insert(key, v, false, places);
        } else put(key,v);
    });
    // A record without a ticker names it in its ID.
    if (applied.has(canonical_key) && applied.get("ticker").kind != Value::Kind::String) {
        const auto ticker = pineforge::source::ticker_id_ticker(applied.at(canonical_key).value);
        if (!ticker.empty()) {
            queue_string("ticker",ticker);
            applied["ticker"] = ticker;
        }
    }
    const auto& runner = si.get("_pineforge_runner_syminfo");
    if (runner.kind == Value::Kind::Object) {
        write_all(2,"pineforge: runner syminfo protocol=1\n");
        if (present(runner.get("type"))) {
            if (auto fn = PF_BATCH_OPTION(lib,strategy_set_syminfo_type)) {
                auto type = as_text(runner.at("type"));
                calls.emplace_back([=]{ fn(state,type.c_str()); });
                applied["type"] = type;
            } else optional.note("type","strategy_set_syminfo_type");
        }
        const auto& extra = runner.get("strings");
        for (const auto& key : extra.keys) {
            const auto& member = extra.at(key);
            if (member.null()) continue;
            const auto value = as_text(member);
            if (value.empty()) continue;
            if (!strings) optional.note(key,"strategy_set_syminfo_string");
            else {
                queue_string(key,value);
                applied[key] = value;
            }
        }
    }
    const auto& numbers = si.get("syminfo_metadata");
    Value submitted = array();
    if (meta) for (std::size_t i = 0; i < numbers.keys.size(); ++i) {
        const auto& key = numbers.keys[i];
        if (key == "qty_step" || key == "mincontract" || key == "trades_at_zero") continue;
        double d;
        try { d = as_number(numbers.items[i]); }
        catch (const std::runtime_error&) { continue; }
        calls.emplace_back([=] { meta(state,key.c_str(),d); });
        Value echo = std::isfinite(d) ? Value(d) : Value(std::isnan(d) ? "nan" : d < 0 ? "-inf" : "inf");
        submitted.items.push_back(array({key, echo}));
    }
    if (!submitted.items.empty()) applied["syminfo_metadata"] = std::move(submitted);
    // No fact of the symbol, so it isn't in `applied`: the report says it of the profile.
    if (meta && in.market.get("days_off").value == "profile") {
        const int until = runner::day_number(in.market.get("days_off_until").value);
        calls.emplace_back([=] { meta(state,"days_off_until",until); });
    }
    // An empty list of the user's own says that the market has none. Then the run asks for none beside the daily file.
    if (const auto& off = si.get("session_holidays"); meta && off.kind == Value::Kind::Array && off.items.empty()
        && (in.market.null() || in.market.get("days_off").value == "own"))
        calls.emplace_back([=] { meta(state,"no_days_off",1); });
    vector<CurrencyPair> pairs;
    if (const auto& rates = si.get("currency_rates"); !rates.null()) {
        try { pairs = currency_pairs(rates); }
        catch (const std::runtime_error& e) { bad_info("syminfo." + string(e.what())); }
    }
    const auto set_rates = PF_BATCH_OPTION(lib,strategy_set_currency_rate_series);
    if (!pairs.empty()) {
        if (!set_rates) missing("strategy_set_currency_rate_series","currency_rates");
        auto records = array();
        for (const auto& pair : pairs) records.items.push_back(rates_record(pair));
        applied["currency_rates"] = std::move(records);
    }
    for (const string key : {"mintick", "pointvalue"}) {
        if (!si.has(key)) continue;
        double d;
        try { d = as_number(si.at(key)); }
        catch (const std::runtime_error&) {
            bad_info("syminfo." + key + " must be a number, got " + si.at(key).dump().substr(0,80));
        }
        if (!(d > 0)) {
            const auto message = "syminfo." + key + " must be positive, got " + si.at(key).dump().substr(0,80);
            if (key == "mintick")
                throw Failure(message,"symbol_feeds_refused",object({{"reason","syminfo_mintick_invalid"}}));
            throw Failure(message,"symbol_metadata_rejected",object({{"field","point_value"}}));
        }
        auto fn = key == "mintick" ? PF_BATCH_OPTION(lib,strategy_set_syminfo_mintick)
                                   : PF_BATCH_OPTION(lib,strategy_set_syminfo_pointvalue);
        if (!fn) missing("strategy_set_syminfo_" + key,key);
        calls.emplace_back([=] { fn(state,d); });
    }
    for (const string key : {"timezone","session"}) {
        const auto& v = si.get(key);
        if (!present(v)) continue;
        auto fn = key == "timezone" ? PF_BATCH_OPTION(lib,strategy_set_syminfo_timezone)
                                    : PF_BATCH_OPTION(lib,strategy_set_syminfo_session);
        if (!fn) missing("strategy_set_syminfo_" + key,key);
        calls.emplace_back([=,value=as_text(v)] { fn(state,value.c_str()); });
    }
    optional.validate();
    for (auto& call : calls) call();
    for (auto& call : dates) call();
    for (const auto& pair : pairs)
        if (set_rates(state,pair.from.c_str(),pair.to.c_str(),pair.times.data(),pair.rates.data(),
                      static_cast<int64_t>(pair.times.size())))
            bad_info("the engine refused syminfo.currency_rates from " + pair.from + " to " + pair.to +
                     ": a pair has two different currency codes, rising times and positive rates");
    if (!table.ticks.empty()) {
        if (set_ticks(state,table.limits.data(),table.ticks.data(),static_cast<int>(table.limits.size())))
            throw Failure("the engine refused syminfo.variable_tick_size " + table.shown,
                          "symbol_metadata_rejected",object({{"field","price_tick_table"}}));
        applied["variable_tick_size"] = table.shown;
    }
    if (!origin.null() && in.chart.count) {
        auto start = in.chart.data()->timestamp;
        applied["series_origin_first_bar_ms"] = start;
        applied["series_origin_offset_ms"] = start - origin.integer();
        if (origin.integer() > start) applied["series_origin_warning"] = "origin_after_first_bar";
    }
    return applied;
}

// A symbol's record can have an object with more numbers, syminfo_metadata. What stands in it and sets nothing there,
// such as a list of days off, is named on the screen and in the report: else the run goes on without that setting, and
// nobody knows. docker/run_json.py has the same rule.
void note_ignored_names(Inputs& in) {
    auto all = array();
    const auto say = [](const string& line) {
        try { write_all(2, line); }
        catch (const std::runtime_error&) {} // a closed screen does not end the run
    };
    const auto look = [&](const Value& info, const string& symbol) {
        const auto& table = info.get("syminfo_metadata");
        // Texts are facts of another symbol, too, but not the fields that the record itself has to name.
        std::set<string> facts{"trades_at_zero"};
        if (!symbol.empty())
            other_fields(table, checked_facts(), [&](const string& key, const Value&) { facts.insert(key); });
        const auto sets = [&](const string& key, const Value& v) {
            if (!symbol.empty()) return facts.count(key) != 0;
            // These four count in the record itself alone.
            if (key == "mintick" || key == "pointvalue" || key == "qty_step" || key == "mincontract") return false;
            try { return as_number(v), true; }
            catch (const std::runtime_error&) { return false; }
        };
        string names;
        for (std::size_t i = 0; i < table.keys.size(); ++i) {
            const auto& key = table.keys[i];
            const auto& v = table.items[i];
            // What the record itself names, too, stands where it belongs.
            if (v.null() || (v.kind == Value::Kind::String && v.value.empty()) || sets(key, v)
                || present(info.get(key))) continue;
            names += (names.empty() ? "" : ", ") + key;
            all.items.push_back(symbol.empty() ? key : symbol + " " + key);
        }
        if (!names.empty())
            say("warning: inside syminfo_metadata" + (symbol.empty() ? symbol : " of " + symbol)
                + " these names set nothing: " + names + ". Write them beside it, in the symbol's record.\n");
        // The chart's form of a list of trading days. facts() keeps it back.
        const auto named = [&](const char* key) { return present(info.get(key)) || present(table.get(key)); };
        if (symbol.empty() || !named("symbol_calendar_days") || named("session_calendar")) return;
        all.items.push_back(symbol + " symbol_calendar_days");
        say("warning: the record of " + symbol + " lists its trading days one by one (symbol_calendar_days). That form "
            "counts for the chart's symbol alone, so the run goes on without this list. Name all days off in "
            "session_holidays, also those of the same year ahead of its first bar, such as 1 January, or all "
            "trading days in session_calendar, one open_ms,close_ms pair per line.\n");
    };
    if (!in.info.null()) look(in.info, {});
    const auto& symbols = in.index.get("symbols");
    for (std::size_t i = 0; i < symbols.keys.size(); ++i)
        if (const auto& info = symbols.items[i].get("syminfo"); !info.null()) look(unwrap(info), symbols.keys[i]);
    if (!all.items.empty()) in.ignored_names = std::move(all);
}

Value install_feeds(const Library& lib, pf_strategy_t state, const Inputs& in) {
    auto applied = metadata(lib, state, in);
    for (const auto& entry : in.instruments) {
        const auto& facts = entry.facts;
        const auto set = PF_BATCH_API(lib, strategy_set_symbol_facts);
        for (const auto& name : facts.keys) {
            auto apply = [&](const Value& v) {
                if (!set(state, entry.key.c_str(), name.c_str(), v.value.c_str())) return;
                const auto refused = feed_error("the engine refused the " + name + " of " + entry.key,
                                                "engine_refused");
                check_engine_status(lib, state, &refused);
            };
            const auto& v = facts.at(name);
            if (v.kind == Value::Kind::Array) for (const auto& row : v.items) apply(row);
            else apply(v);
        }
        for (const auto& feed : entry.feeds) {
            const auto& b = feed.bars;
            // The rows live here until the run ends. Lent, no bar is held twice.
            const auto lend = PF_BATCH_OPTION(lib, strategy_set_symbol_feed_borrowed_v1);
            const auto install = lend ? lend : PF_BATCH_API(lib, strategy_set_symbol_feed);
            handoff(b, true);
            check(!install(state, entry.key.c_str(), feed.frame.c_str(), b.data(), b.ends(), b.count),
                  "refused auxiliary feed");
            if (!feed.extras) continue;
            for (std::size_t i = 0; i < feed.extras->names.size(); ++i) {
                const auto& name = feed.extras->names[i];
                if (PF_BATCH_API(lib, strategy_set_symbol_feed_column)(
                        state, entry.key.c_str(), feed.frame.c_str(), name.c_str(),
                        feed.extras->values[i].data(), b.count)) {
                    const auto refused = feed_error("the engine refused the column " + name + " of " +
                                                    entry.key + "@" + feed.frame, "engine_refused");
                    check_engine_status(lib, state, &refused);
                }
            }
        }
    }
    if (!in.own_feeds.empty()) {
        const auto install = PF_BATCH_OPTION(lib, strategy_set_native_security_feed);
        if (!install)
            throw Failure("--symbol-feeds: the strategy library has no strategy_set_native_security_feed, "
                          "so the chart's own feeds cannot be installed", "strategy_library_incompatible",
                          object({{"reason","setter_missing"},{"missing","strategy_set_native_security_feed"}}));
        for (const auto& feed : in.own_feeds) {
            const auto& b = feed.bars;
            handoff(b, true);
            if (install(state, feed.frame.c_str(), b.data(), b.count)) {
                const auto refused = feed_error("the engine refused the chart's own feed at " + feed.frame,
                                                "engine_refused");
                check_engine_status(lib, state, &refused);
            }
        }
    }
    for (const auto& series : in.recorded) {
        const auto& times = series.rows.times;
        if (PF_BATCH_API(lib, strategy_set_recorded_series)(
                state, series.key.c_str(), times.data(), series.rows.values.front().data(),
                static_cast<int>(times.size()))) {
            const auto refused = feed_error("the engine refused the recorded series " + series.key,
                                            "engine_refused");
            check_engine_status(lib, state, &refused);
        }
    }
    return applied;
}
} // namespace pineforge::batch
