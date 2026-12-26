// SPDX-License-Identifier: Apache-2.0
// The facts of a symbol, for pineforge-run and for pineforge-live: from the user's file, and from a market profile for
// what the user leaves open. docker/run_json.py has the same rules.
#include "symbol_file.hpp"
#include "currency_rates.hpp"
#include "json.hpp"
#include "market_facts.hpp"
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
// Which closing prints the feed sends: true, false and "all" become the number that the engine takes. Any other word is
// refused by name, because it would set nothing.
void read_closing_prints(Value& record) {
    for (std::size_t i = 0; i < record.keys.size(); ++i) {
        auto& said = record.items[i];
        if (record.keys[i] == "syminfo_metadata") read_closing_prints(said);
        if (record.keys[i] != "closing_prints" || said.null() || said.kind == Value::Kind::Number
            || (said.kind == Value::Kind::String && said.value.empty())) continue;
        try { said = said.value == "all" ? 2.0 : as_number(said); }
        catch (const std::runtime_error&) {
            bad_info("syminfo.closing_prints must be true, false or \"all\", got " + said.dump().substr(0,80));
        }
    }
}
Value record_in(const Value& doc, const string& from) {
    auto record = doc.has("syminfo") ? doc.at("syminfo") : doc;
    if (record.kind != Value::Kind::Object)
        throw Failure(from + ": the syminfo is not a JSON object", "syminfo_unreadable",
                      object({{"reason","not_object"}}));
    read_closing_prints(record);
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
} // namespace

Value read_symbol_file(const string& path) {
    const string from = "--syminfo: " + path;
    string text;
    try { text = read_file(path); }
    catch (const std::runtime_error&) {
        const auto number = errno;
        throw Failure(from + ": " + std::strerror(number), "syminfo_unreadable", object({{"reason","io"}}));
    }
    return record_in(parsed(text,from),from);
}

MarketProfile market_profile(const string& name, const Value& said) {
    const string option = "--market-profile", from = option + ": " + name;
    const auto text = profile_text(name,option);
    const auto doc = parsed(text,from);
    const auto& facts = record_in(doc,from);
    const auto& head = doc.get("profile");
    // The profile's hours go with its time zone. Without others the run would count round the clock.
    const auto &zone = facts.get("timezone"), &own_zone = said.get("timezone");
    if (given(own_zone) && given(zone) && own_zone.value != zone.value && has_hours(facts.get("session").value)
        && !given(said.get("session")))
        throw Failure(from + ": your timezone " + own_zone.value + " isn't the profile's " + zone.value
                          + "; say the session, too, or leave the timezone out",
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
    profile.told = object({{"name",name},{"words",head.get("name")},{"checked",head.get("checked")},
        {"days_off_until",head.get("days_off_until")},{"source",head.get("source")},{"sha256",sha(text)},
        {"set_over_it",over},{"days_off",days}});
    profile.noted = object({{"name",name},{"sha256",sha(text)},{"profile",head},{"facts",facts},{"syminfo",facts}});
    const bool own_hours = own(said,"session") || own(said,"session_kind") || own(said,"regular_hours");
    profile.sister = {name,own_hours ? string() : head.get("sister").value,
                      facts.get("session_kind").value == "extended"};
    return profile;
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

void add_to(Value& record, const Value& more) {
    Value::Places places;
    for (std::size_t i = 0; i < more.keys.size(); ++i) record.insert(more.keys[i],more.items[i],false,places);
}

void tell(const MarketProfile& profile, MarketFacts& result) {
    const auto word = [&](const char* name) -> const string& { return profile.told.at(name).value; };
    const auto& days = word("days_off");
    const auto& until = word("days_off_until");
    result.days_off = days;
    result.days_off_until = until;
    result.noted = profile.noted.dump();
    result.sister = profile.sister;
    result.told = "market profile " + word("name") + ", checked on " + word("checked")
        + (days == "own" ? ", days off of your own" : days == "none" ? ", no days off"
           : until.empty() ? ", with days off" : ", days off up to " + until);
    vector<string> over;
    for (const auto& name : profile.told.at("set_over_it").items) over.push_back(name.value);
    if (!over.empty()) result.told += "; your own values go before its " + joined(over);
}
} // namespace

MarketFacts market_facts(const string& file, const string& profile, const vector<std::pair<string,string>>& line) {
    MarketFacts result;
    auto said = record_of(line);
    const auto own = file.empty() ? object() : under(read_symbol_file(file),said,false);
    auto record = own;
    if (!profile.empty()) {
        add_to(said,own);
        auto chosen = market_profile(profile,said);
        add_to(record,chosen.facts);
        // The note has the record that the run goes by, so that it can stand in for both files. A value of the ledger
        // can have 1 MiB: beside a longer file the note has the profile's facts alone.
        auto whole = chosen.noted;
        whole["syminfo"] = record;
        if (whole.dump().size() <= 1024 * 1024) chosen.noted = std::move(whole);
        tell(chosen,result);
    }
    read_facts(record,result.facts);
    std::set<string> set;
    for (const auto& fact : result.facts) set.insert(fact.name);
    for (std::size_t i = 0; i < own.keys.size(); ++i) {
        const auto& name = own.keys[i];
        if (given(own.items[i]) && !set.count(name) && name != "syminfo_metadata" && !is_day_list(name))
            result.unused.push_back(name);
    }
    return result;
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
               "day then; over history the bars show the days on most markets. Name the days off in session_holidays.";
    const std::time_t seconds = last_bar_ms / 1000 - (last_bar_ms % 1000 < 0);
    std::tm calendar{};
    char day[32];
    if (days_off != "profile" || until.empty() || !::gmtime_r(&seconds,&calendar)
        || !std::strftime(day,sizeof day,"%Y-%m-%d",&calendar) || until >= day) return {};
    return "the days off of the market profile " + profile + " end with " + until + ", and the last bar is of " + day
        + ". Behind that day each weekday counts as a trading day. Give a whole list of your own in session_holidays.";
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
                       ? "no days off in it, name them in session_holidays" : "no days off") + "\n";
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
