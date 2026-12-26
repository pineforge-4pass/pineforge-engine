// SPDX-License-Identifier: Apache-2.0
// The facts of a symbol, for pineforge-run and for pineforge-live: from the user's file, and from a market profile for
// what the user leaves open. docker/run_json.py has the same rules.
#include "symbol_file.hpp"
#include "currency_rates.hpp"
#include "json.hpp"
#include "market_facts.hpp"
#include "../src/trading_day.hpp"
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <system_error>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace pineforge::batch {
namespace fs = std::filesystem;

fs::path install_prefix() {
#ifdef __APPLE__
    std::uint32_t n = 0;
    _NSGetExecutablePath(nullptr,&n);
    vector<char> path(n);
    check(!_NSGetExecutablePath(path.data(),&n),"cannot locate this program");
    const auto self = fs::canonical(path.data());
#else
    const auto self = fs::canonical("/proc/self/exe");
#endif
    return self.parent_path().parent_path();
}

void bad_info(const string& message) {
    throw Failure(message,"syminfo_unreadable",object({{"reason","value_type"}}));
}

double as_number(const Value& v) {
    if (v.kind == Value::Kind::Bool) return v.yes() ? 1.0 : 0.0;
    if (v.kind != Value::Kind::String) return v.numeric();
    const string s = trim(v.value);
    char* end = nullptr;
    const double d = std::strtod(s.c_str(), &end);
    check(!s.empty() && end == s.c_str() + s.size(), "expected a number");
    return d;
}

bool read_trades_at_zero(Value& record, const string& whose) {
    bool yes = false;
    for (std::size_t i = 0; i < record.keys.size(); ++i) {
        auto& said = record.items[i];
        if (record.keys[i] == "syminfo_metadata") yes = read_trades_at_zero(said, whose) || yes;
        const bool text = said.kind == Value::Kind::String;
        if (record.keys[i] != "trades_at_zero" || said.null() || (text && said.value.empty())) continue;
        double number = -1;
        try { number = as_number(text ? Value(runner::number_of("trades_at_zero",said.value)) : said); }
        catch (const std::runtime_error&) {}
        if (number != 0 && number != 1)
            bad_info(whose + "syminfo.trades_at_zero must be true or false, got " + said.dump().substr(0,80));
        said = number;
        yes = yes || number == 1;
    }
    return yes;
}

namespace {
constexpr auto profile_folder = "share/pineforge/market-profiles";

// `from` stands in front of a refusal and names the file.
Value parsed(const string& text, const string& from) {
    try {
        return live::BasicJsonParser<Value>(text,false,text.size(),true).run();
    } catch (const std::runtime_error& e) {
        throw Failure(from + " is not JSON: " + e.what(), "syminfo_unreadable", object({{"reason","not_json"}}));
    }
}
// Which closing prints the feed sends: true, false, "last" and "all" become the number that the engine takes. Any other
// word is refused by name, because it would set nothing. The answer is whether one was "last", which has the number of
// true and says more.
bool read_closing_prints(Value& record) {
    bool last = false;
    for (std::size_t i = 0; i < record.keys.size(); ++i) {
        auto& said = record.items[i];
        if (record.keys[i] == "syminfo_metadata") last = read_closing_prints(said) || last;
        if (record.keys[i] != "closing_prints" || said.null() || said.kind == Value::Kind::Number
            || (said.kind == Value::Kind::String && said.value.empty())) continue;
        const bool named = said.kind == Value::Kind::String && said.value == "last";
        last = last || named;
        try { said = said.value == "all" ? 2.0 : named ? 1.0 : as_number(said); }
        catch (const std::runtime_error&) {
            bad_info("syminfo.closing_prints must be true, false, \"last\" or \"all\", got "
                     + said.dump().substr(0,80));
        }
    }
    return last;
}
Value record_in(const Value& doc, const string& from, bool* last_print = nullptr) {
    auto record = doc.has("syminfo") ? doc.at("syminfo") : doc;
    if (record.kind != Value::Kind::Object)
        throw Failure(from + ": the syminfo is not a JSON object", "syminfo_unreadable",
                      object({{"reason","not_object"}}));
    const bool last = read_closing_prints(record);
    read_trades_at_zero(record);
    if (last_print) *last_print = last;
    return record;
}

vector<string> profile_names() {
    vector<string> names;
    std::error_code none; // without the folder there are no profiles
    for (const auto& entry : fs::directory_iterator(install_prefix()/profile_folder,none))
        if (entry.path().extension() == ".json") names.push_back(entry.path().stem().string());
    std::sort(names.begin(),names.end());
    return names;
}
string joined(const vector<string>& names) {
    string list;
    for (const auto& name : names) list += (list.empty() ? "" : ", ") + name;
    return list;
}
} // namespace

string market_profile_file(const string& name) { return (install_prefix()/profile_folder/(name + ".json")).string(); }

namespace {
// Only a file that is among the names is opened, so a name can be no path.
string profile_text(const string& name, const string& option) {
    const auto names = profile_names();
    const auto folder = install_prefix()/profile_folder;
    if (std::find(names.begin(),names.end(),name) == names.end())
        throw Failure(option + ": there is no market profile \"" + name + "\"; "
                          + (names.empty() ? "none is installed in " + folder.string() : "there are " + joined(names)),
                      "run_request_invalid", object({{"option","arguments"}}), 2);
    return read_file(market_profile_file(name));
}

constexpr const char* day_lists[] = {"session_holidays","session_corrections"};
bool is_day_list(const string& name) { return name == day_lists[0] || name == day_lists[1]; }
// The date in a row of one of them.
const string& date_of(const Value& row) { return row.items.empty() ? row.value : row.items.front().value; }

// Whether a record says something there. null and an empty text leave a fact open.
bool given(const Value& v) { return !v.null() && !(v.kind == Value::Kind::String && v.value.empty()); }
// The table syminfo_metadata takes numbers, but not these four. They count beside it alone.
bool in_table(const string& name, const Value& v) {
    if (name == "mintick" || name == "pointvalue" || name == "qty_step" || name == "mincontract") return false;
    try { return std::isfinite(as_number(v)); }
    catch (const std::runtime_error&) { return false; }
}
// Round the clock there are no days off, and a time zone moves no hours.
bool has_hours(const string& session) { return !session.empty() && session != "24x7"; }
// Hours that name no days mean Monday to Friday.
string plain(const string& hours) {
    constexpr string_view days = ":23456";
    const auto size = hours.size() > days.size() ? hours.size() - days.size() : 0;
    return size && hours.compare(size,days.size(),days) == 0 ? hours.substr(0,size) : hours;
}

// What of `lower`, a profile or the user's file, still counts beside `upper`, whose word goes first, name by name.
Value under(const Value& lower, const Value& upper, bool profile) {
    std::set<string> gone;
    for (std::size_t i = 0; i < upper.keys.size(); ++i) if (given(upper.items[i])) gone.insert(upper.keys[i]);
    const auto& table = upper.get("syminfo_metadata");
    for (std::size_t i = 0; i < table.keys.size(); ++i)
        if (in_table(table.keys[i],table.items[i])) gone.insert(table.keys[i]);
    const auto says = [said = gone](const char* name) { return said.count(name) != 0; };
    // The hours of single dates are joined, date by date. What is no list there counts as it is, and is refused later.
    if (upper.get("session_corrections").kind == Value::Kind::Array) gone.erase("session_corrections");
    const auto other = [&](const char* name) { // than the text that the lower one has there
        const auto& text = lower.get(name);
        return says(name) && given(text) && plain(text.value) != plain(upper.get(name).value);
    };
    const auto drop = [&](std::initializer_list<const char*> names) { gone.insert(names.begin(),names.end()); };
    // These names state one fact together. With the lower ones left beside it, a run would count by them.
    // The price step: one number, two counts, or a table by price.
    if (says("mintick")) drop({"pricescale","minmove","variable_tick_size"});
    if (says("variable_tick_size") || says("pricescale") || says("minmove")) drop({"pricescale","minmove"});
    if (says("pricescale") && says("minmove")) drop({"mintick","variable_tick_size"});
    if (says("mincontract")) drop({"qty_step"});
    if (other(canonical_key)) drop({"ticker","pro_name","prefix","root"});
    // The hours of a profile: days with hours of their own go with the usual ones, and all of them with the time zone.
    // The list of all trading days leaves out the days off, and has the hours of the short ones. The hours in a file
    // are the user's own words, as those on the line are.
    if (profile && other("timezone") && has_hours(lower.get("session").value))
        drop({"session","session_corrections","regular_hours","extended_hours"});
    if (profile && other("session")) drop({"session_corrections"});
    if (profile && says("symbol_calendar_days")) drop({"session_holidays","session_corrections"});
    // A date stands in one of the two lists, and what the upper one says of it counts.
    std::set<string> dates;
    for (const auto* list : day_lists) for (const auto& row : upper.get(list).items) dates.insert(date_of(row));
    auto left = object();
    Value::Places places;
    for (std::size_t i = 0; i < lower.keys.size(); ++i) {
        if (gone.count(lower.keys[i])) continue;
        auto item = lower.items[i];
        if (is_day_list(lower.keys[i]))
            item.items.erase(std::remove_if(item.items.begin(),item.items.end(),
                [&](const Value& row) { return dates.count(date_of(row)) != 0; }),item.items.end());
        else if (lower.keys[i] == "syminfo_metadata") item = under(item,upper,profile); // the same names once more
        left.insert(lower.keys[i],std::move(item),false,places);
    }
    return left;
}

// The file of a profile, as it lies in the folder today.
struct ProfileFile {
    string name, sum;
    Value head, facts;
};
ProfileFile profile_file(const string& name) {
    const string option = "--market-profile", from = option + ": " + name;
    const auto text = profile_text(name,option);
    const auto doc = parsed(text,from);
    return {name,sha(text),doc.get("profile"),record_in(doc,from)};
}

// What of a profile counts beside what the user has said.
MarketProfile beside(const ProfileFile& file, const Value& said) {
    const auto &facts = file.facts, &head = file.head;
    // The profile's hours go with its time zone. Without others the run would count round the clock.
    const auto &zone = facts.get("timezone"), &own_zone = said.get("timezone");
    if (given(own_zone) && given(zone) && own_zone.value != zone.value && has_hours(facts.get("session").value)
        && !given(said.get("session")))
        throw Failure("--market-profile: " + file.name + ": your timezone " + own_zone.value + " isn't the profile's "
                          + zone.value + "; say the session, too, or leave the timezone out",
                      "run_request_invalid", object({{"option","arguments"}}), 2);
    MarketProfile profile;
    profile.facts = under(facts,said,true);
    auto over = array();
    for (std::size_t i = 0; i < facts.keys.size(); ++i)
        if (profile.facts.get(facts.keys[i]).dump() != facts.items[i].dump()) over.items.emplace_back(facts.keys[i]);
    // Whose days off count. The list of all trading days, also in the table, says it for every day. Of the days with
    // hours of their own only the word DAYOFF names one.
    const auto own = [&](const Value& record, const char* list) { return given(record.get(list)); };
    const auto& corrections = said.get("session_corrections").items;
    const bool by_word = std::any_of(corrections.begin(),corrections.end(),[](const Value& row) {
        return row.items.size() == 2 && names_day_off(row.items[1].value);
    });
    const char* const days = own(said,"session_holidays") || own(said,"symbol_calendar_days")
            || own(said.get("syminfo_metadata"),"symbol_calendar_days") ? "own"
        : !profile.facts.get("session_holidays").items.empty() ? "profile" : by_word ? "own" : "none";
    // From whom the dates with hours of their own are, and on which dates of the profile the user's word counts.
    const auto dates = [](const Value& list) {
        auto result = array();
        for (const auto& row : list.items) result.items.push_back(row.items.empty() ? row : row.items.front());
        return result;
    };
    auto days_over = array();
    for (const string list : day_lists) {
        if (!profile.facts.has(list)) continue; // all of it is gone, and `over` has its name
        std::set<string> left;
        for (const auto& row : profile.facts.at(list).items) left.insert(date_of(row));
        const auto all = dates(facts.at(list));
        for (const auto& date : all.items) if (!left.count(date.value)) days_over.items.push_back(date);
    }
    profile.told = object({{"name",file.name},{"words",head.get("name")},{"checked",head.get("checked")},
        {"days_off_until",head.get("days_off_until")},{"source",head.get("source")},{"sha256",file.sum},
        {"set_over_it",over},{"days_off",days},{"session_corrections",object({
            {"profile",dates(profile.facts.get("session_corrections"))},
            {"own",dates(said.get("session_corrections"))},{"set_over_it",days_over}})}});
    const bool own_hours = own(said,"session") || own(said,"session_kind") || own(said,"regular_hours");
    profile.sister = {file.name,own_hours ? string() : head.get("sister").value,
                      facts.get("session_kind").value == "extended"};
    return profile;
}
} // namespace

Value read_symbol_file(const string& path, bool* last_print) {
    const string from = "--syminfo: " + path;
    string text;
    try { text = read_file(path); }
    catch (const std::runtime_error&) {
        const auto number = errno;
        throw Failure(from + ": " + std::strerror(number), "syminfo_unreadable", object({{"reason","io"}}));
    }
    return record_in(parsed(text,from),from,last_print);
}

MarketProfile market_profile(const string& name, const Value& said) { return beside(profile_file(name),said); }

void add_facts(Value& record, const Value& lower) {
    Value::Places places;
    for (std::size_t i = 0; i < lower.keys.size(); ++i) {
        auto item = lower.items[i];
        if (is_day_list(lower.keys[i]) && item.kind == Value::Kind::Array) { // the upper rows first
            const auto& rows = record.get(lower.keys[i]).items;
            item.items.insert(item.items.begin(),rows.begin(),rows.end());
        }
        record.insert(lower.keys[i],std::move(item),false,places);
    }
}
} // namespace pineforge::batch

namespace pineforge::runner {
using namespace pineforge::batch;
namespace {
// A number as people write it: 0.05, 5 and 1893456000000.
string spelled(double number) {
    auto text = Value(number).value;
    if (text.size() > 2 && text.compare(text.size() - 2,2,".0") == 0) text.resize(text.size() - 2);
    return text;
}

// Hands on each fact of a record as pineforge-run takes it, and refuses in the same words what that one refuses.
void read_facts(const Value& record, vector<MarketFacts::Fact>& facts) {
    const auto put = [&](const string& name, const string& value, bool number) {
        facts.push_back({name,value,number});
    };
    const auto shown = [&](const string& name) { return record.get(name).dump().substr(0,80); };
    for (const string name : {"qty_step","mincontract"}) {
        const auto& lot = record.get(name);
        if (lot.null()) continue;
        if (lot.kind != Value::Kind::Number || !(lot.numeric() > 0))
            bad_info("syminfo." + name + " must be a positive finite number, got " + shown(name));
        put(name,spelled(lot.numeric()),true);
    }
    if (const auto& origin = record.get("series_origin_ms"); !origin.null()) {
        if (!origin.integral() || origin.numeric() <= 0)
            bad_info("syminfo.series_origin_ms must be a positive JSON integer, got " + shown("series_origin_ms"));
        put("series_origin_ms",origin.value,true);
    }
    for (const string name : {"mintick","pointvalue"}) {
        if (!record.has(name)) continue;
        double number = 0;
        try { number = as_number(record.at(name)); }
        catch (const std::runtime_error&) { bad_info("syminfo." + name + " must be a number, got " + shown(name)); }
        if (!(number > 0)) bad_info("syminfo." + name + " must be positive, got " + shown(name));
        put(name,spelled(number),true);
    }
    try {
        sessions(record,[&](const string& name, int day, const char* hours) {
            put(name,std::to_string(day) + (hours ? "=" + string(hours) : ""),false);
        });
    } catch (const std::runtime_error& e) { bad_info(e.what()); }
    for (const string name : {"country","session_kind","regular_hours","extended_hours",canonical_key,"pro_name",
                              "timezone","session","variable_tick_size"}) {
        const auto& text = record.get(name);
        if (text.null() || (name != "session_kind" && text.kind == Value::Kind::String && text.value.empty())) continue;
        if (text.kind != Value::Kind::String || text.value.find('\0') != string::npos)
            bad_info("syminfo." + name + " must be text");
        if (name == "session_kind" && text.value != "regular" && text.value != "extended")
            bad_info("syminfo.session_kind must be regular or extended");
        put(name,text.value,false);
    }
    if (const auto& rates = record.get("currency_rates"); !rates.null()) {
        try { (void)currency_pairs(rates); }
        catch (const std::runtime_error& e) { bad_info("syminfo." + string(e.what())); }
        put("currency_rates",rates.dump(),false);
    }
    vector<string> done{"qty_step","mincontract","series_origin_ms","mintick","pointvalue","country","session_kind",
                        "regular_hours","extended_hours",canonical_key,"pro_name","timezone","session",
                        "variable_tick_size"};
    // The numbers in the table syminfo_metadata go before the same names beside it.
    const auto& table = record.get("syminfo_metadata");
    std::map<string,double> numbers;
    for (std::size_t i = 0; i < table.keys.size(); ++i)
        if (in_table(table.keys[i],table.items[i])) numbers[table.keys[i]] = as_number(table.items[i]);
    for (const auto& row : numbers) done.push_back(row.first);
    other_fields(record,done,[&](const string& name, const Value& v) {
        const bool number = v.kind != Value::Kind::String;
        put(name,number ? spelled(v.numeric()) : v.value,number);
    });
    for (const auto& [name, number] : numbers) put(name,spelled(number),true);
}

// What the user has said on the line, as a record: its names and its dates decide what counts of a file.
Value record_of(const vector<std::pair<string,string>>& line) {
    auto said = object();
    Value::Places places;
    for (const auto& [name, value] : line) {
        if (!is_day_list(name)) {
            said.insert(name,value,false,places);
            continue;
        }
        auto& rows = said[name];
        rows.kind = Value::Kind::Array;
        const auto date = value.substr(0,8); // its hours follow behind a "="
        rows.items.push_back(value.size() > 9 ? array({date,value.substr(9)}) : Value(date));
    }
    return said;
}

void tell(const MarketProfile& profile, MarketFacts& result) {
    const auto word = [&](const char* name) -> const string& { return profile.told.at(name).value; };
    const auto& days = word("days_off");
    const auto& until = word("days_off_until");
    result.days_off = days;
    result.days_off_until = until;
    result.sister = profile.sister;
    auto told = "market profile " + word("name") + ", checked on " + word("checked")
        + (days == "own" ? ", days off of your own" : days == "none" ? ", no days off"
           : until.empty() ? ", with days off" : ", days off up to " + until);
    const auto count = [&](const char* whose) {
        return profile.told.at("session_corrections").at(whose).items.size();
    };
    if (count("own") && count("profile") + count("set_over_it"))
        told += "; days with hours of their own: " + std::to_string(count("profile")) + " of the profile's and "
            + std::to_string(count("own")) + " of yours";
    vector<string> over;
    for (const auto& name : profile.told.at("set_over_it").items) over.push_back(name.value);
    if (!over.empty()) told += "; your own values go before its " + joined(over);
    result.told.push_back(told);
}

// A fact as one text, a row in a list of days as its date and its hours.
string words_of(const Value& v) {
    if (v.kind == Value::Kind::Number) return spelled(v.numeric());
    if (v.kind == Value::Kind::Object) return v.dump();
    if (v.kind != Value::Kind::Array) return v.value;
    string text;
    for (const auto& item : v.items) text += (text.empty() ? "" : " ") + words_of(item);
    return text;
}

constexpr auto behind_all_days = "99999999";

// What `now` has otherwise than `old`, name by name. Of the lists of days it compares the days ahead of `end`.
string differences(const Value& old, const Value& now, const string& end = behind_all_days) {
    string text;
    const auto add = [&](const string& one) { text += (text.empty() ? "" : "; ") + one; };
    const auto shown = [](const string& words) {
        return words.empty() ? string("none") : words.size() > 80 ? words.substr(0,80) + "..." : words;
    };
    std::set<string> names(old.keys.begin(),old.keys.end());
    names.insert(now.keys.begin(),now.keys.end());
    for (const auto& name : names) {
        const auto &was = old.get(name), &is = now.get(name);
        if (!is_day_list(name)) {
            if (words_of(was) != words_of(is)) add(name + " " + shown(words_of(was)) + " -> " + shown(words_of(is)));
            continue;
        }
        const auto only_in = [&](const Value& these, const Value& those) {
            std::set<string> known;
            for (const auto& row : those.items) known.insert(words_of(row));
            vector<string> days;
            for (const auto& row : these.items)
                if (date_of(row) < end && !known.count(words_of(row))) days.push_back(words_of(row));
            return joined(days);
        };
        if (const auto days = only_in(is,was); !days.empty()) add(name + " new " + days);
        if (const auto days = only_in(was,is); !days.empty()) add(name + " gone " + days);
    }
    return text;
}

// The trading day of a time, as the lists of days write one. Behind all days where nothing tells it.
string trading_day(const string& session, const string& timezone, const std::optional<int64_t>& ms) {
    const auto day = ms ? internal::trading_day_at(*ms,timezone.empty() ? "UTC" : timezone,session) : std::nullopt;
    if (!day) return behind_all_days;
    const auto date = native_calendar::native_civil_date(day->date);
    return std::to_string(date.year * 10000 + date.month * 100 + date.day);
}

// The facts of a profile for a run that goes on with its ledger: the noted ones, and from those of today the days from
// `ahead` on. So a run keeps what it has gone by, and still hears of a day off that lies ahead.
Value going_on(const Value& noted, const Value& today, const string& ahead) {
    auto facts = noted;
    for (const string list : day_lists) {
        auto rows = array();
        for (const auto& row : noted.get(list).items) if (date_of(row) < ahead) rows.items.push_back(row);
        for (const auto& row : today.get(list).items) if (date_of(row) >= ahead) rows.items.push_back(row);
        if (facts.has(list) || !rows.items.empty()) facts[list] = std::move(rows);
    }
    return facts;
}

// A text that nobody can read is no note.
Value read_note(const LedgerNote& ledger) {
    try { if (!ledger.text.empty()) return parse(ledger.text); }
    catch (const std::runtime_error&) {}
    return object();
}
} // namespace

MarketFacts market_facts(const string& file, const string& profile, const FactPairs& line, const LedgerNote& ledger) {
    MarketFacts result;
    auto said = record_of(line);
    const auto own = file.empty() ? object() : under(read_symbol_file(file,&result.last_print),said,false);
    add_facts(said,own);
    auto record = own, note = object();
    if (!profile.empty()) {
        auto chosen = profile_file(profile);
        const auto old = read_note(ledger);
        const auto& noted = old.get("facts");
        string ahead, kept;
        if (noted.kind == Value::Kind::Object && old.get("name").value == profile) {
            const auto hours = [&](const char* name) { return (given(said.get(name)) ? said : noted).get(name).value; };
            const auto today = std::exchange(chosen.facts,
                going_on(noted,chosen.facts,trading_day(hours("session"),hours("timezone"),ledger.last)));
            const auto counts = [&](const Value& facts) { return under(facts,said,true); };
            ahead = differences(counts(noted),counts(chosen.facts));
            kept = differences(counts(chosen.facts),counts(today));
        }
        const auto found = beside(chosen,said);
        add_facts(record,found.facts);
        tell(found,result);
        if (!ahead.empty()) result.told.push_back("the market profile has other days ahead now: " + ahead);
        if (!kept.empty())
            result.told.push_back("the market profile has other facts now, and the ledger goes on with its own: " + kept
                                  + ". A new ledger takes the profile's");
        note = object({{"name",profile},{"sha256",chosen.sum},{"profile",chosen.head},{"facts",chosen.facts},
                       {"syminfo",chosen.facts}});
    }
    read_facts(record,result.facts);
    // The note has the record that the run goes by, so that it can stand in for both files, and all facts of the run
    // with those of the line. A value of the ledger can have 1 MiB: beside a longer file the note has the profile's
    // facts alone.
    auto all = line;
    for (const auto& fact : result.facts) all.emplace_back(fact.name,fact.value);
    auto whole = note;
    whole["syminfo"] = record;
    // The number 1 says less than the word, and a start that has the note as its file would ask for it.
    if (result.last_print) whole["syminfo"]["closing_prints"] = "last";
    whole["run"] = record_of(all);
    result.noted = whole.dump();
    if (result.noted.size() > 1024 * 1024) result.noted = profile.empty() ? "" : note.dump();
    std::set<string> set;
    for (const auto& fact : result.facts) set.insert(fact.name);
    for (std::size_t i = 0; i < own.keys.size(); ++i) {
        const auto& name = own.keys[i];
        if (given(own.items[i]) && !set.count(name) && name != "syminfo_metadata" && !is_day_list(name))
            result.unused.push_back(name);
    }
    return result;
}

string other_facts(const FactPairs& facts, const LedgerNote& ledger) {
    const auto old = read_note(ledger);
    if (!old.has("run")) return {}; // the first version of the note doesn't have the facts of the line
    const auto& run = old.at("run");
    return differences(run,record_of(facts),
                       trading_day(run.get("session").value,run.get("timezone").value,ledger.last));
}

string sister_fits(const SisterProfile& profiles, bool days, bool shown) {
    const auto& [chosen, other, extended] = profiles;
    // A chart of days has the regular hours alone with the first of the two, also over bars that have others.
    if (other.empty() || !(days ? extended : shown)) return {};
    const auto is_for = "the market profile " + chosen + " is for ", take = " take " + other + ".";
    if (days)
        return is_for + "a chart of minutes or hours. The days that the run joins from shorter bars have the early and "
               "late ones in them, too, and those that a script requests on TradingView don't. For a chart of days or "
               "longer" + take;
    return extended ? is_for + "data with early and late bars. If yours have the regular hours alone," + take
                    : is_for + "the regular hours alone. If your data have early or late bars," + take;
}

string days_off_missing(const string& profile, const string& days_off, const string& until, const string& session,
                        int64_t last_bar_ms) {
    if (days_off == "none" && has_hours(session))
        return "the market profile " + profile + " has no days off in it. A live run counts each weekday as a trading "
               "day then; over history the bars of most markets show the days off, but not those with some hours of "
               "trading. Name all days off in session_holidays, also those of the same year ahead of your first bar, "
               "such as 1 January.";
    const std::time_t seconds = last_bar_ms / 1000 - (last_bar_ms % 1000 < 0);
    std::tm calendar{};
    char day[32];
    if (days_off != "profile" || until.empty() || !::gmtime_r(&seconds,&calendar)
        || !std::strftime(day,sizeof day,"%Y-%m-%d",&calendar) || until >= day) return {};
    return "the days off of the market profile " + profile + " end with " + until + ", and the last bar is of " + day
        + ". Behind that day each weekday counts as a trading day. Give a whole list of your own in session_holidays, "
          "also with the days off of the same year ahead of your first bar, such as 1 January.";
}

int day_number(const string& day) {
    string digits;
    for (const char c : day) if (c != '-') digits += c;
    return parse_session_date(digits);
}

std::optional<int> print_market_profiles(int argc, char** argv, const char* program) {
    const string option = argc > 1 ? argv[1] : "";
    const bool show = option == "--show-market-profile";
    if (!show && option != "--list-market-profiles") return {};
    try {
        check(argc == (show ? 3 : 2),option + (show ? " takes one name" : " takes no value"));
        string text;
        if (show) {
            text = profile_text(argv[2],option);
            if (text.empty() || text.back() != '\n') text += '\n';
        } else {
            for (const auto& name : profile_names()) {
                const auto doc = parsed(profile_text(name,option),option + ": " + name);
                const auto& facts = record_in(doc,option + ": " + name);
                const auto& head = doc.get("profile");
                const auto& until = head.get("days_off_until").value;
                const auto& hours = facts.get("session").value;
                text += name + ": " + head.get("name").value + "; " + hours + " " + facts.get("timezone").value
                    + "; checked on " + head.get("checked").value + "; "
                    + (!until.empty() ? "days off up to " + until : has_hours(hours)
                       ? "no days off in it, name all of them in session_holidays, also those of the same year ahead "
                         "of your first bar, such as 1 January" : "no days off") + "\n";
            }
            check(!text.empty(),option + ": none is installed in " + (install_prefix()/profile_folder).string());
        }
        check(std::fwrite(text.data(),1,text.size(),stdout) == text.size() && !std::fflush(stdout),"short write");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s: %s\n",program,error.what());
        return 2;
    }
}
} // namespace pineforge::runner
