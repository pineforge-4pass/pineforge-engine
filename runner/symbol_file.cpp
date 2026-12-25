// SPDX-License-Identifier: Apache-2.0
// The facts of a symbol, for pineforge-run and for pineforge-live: from the user's file, and from a market profile for
// what the user leaves open. docker/run_json.py has the same rules.
#include "symbol_file.hpp"
#include "currency_rates.hpp"
#include "json.hpp"
#include "market_facts.hpp"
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
// Whether the feed sends closing prints: true and false become the number that the engine takes. Any other word is
// refused by name, because it would set nothing.
void read_closing_prints(Value& record) {
    for (std::size_t i = 0; i < record.keys.size(); ++i) {
        auto& said = record.items[i];
        if (record.keys[i] == "syminfo_metadata") read_closing_prints(said);
        if (record.keys[i] != "closing_prints" || said.null() || said.kind == Value::Kind::Number
            || (said.kind == Value::Kind::String && said.value.empty())) continue;
        try { said = as_number(said); }
        catch (const std::runtime_error&) {
            bad_info("syminfo.closing_prints must be true or false, got " + said.dump().substr(0,80));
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
// Only a file that is among the names is opened, so a name can be no path.
string profile_text(const string& name, const string& option) {
    const auto names = profile_names();
    const auto folder = install_prefix()/profile_folder;
    if (std::find(names.begin(),names.end(),name) == names.end())
        throw Failure(option + ": there is no market profile \"" + name + "\"; "
                          + (names.empty() ? "none is installed in " + folder.string() : "there are " + joined(names)),
                      "run_request_invalid", object({{"option","arguments"}}), 2);
    return read_file((folder/(name + ".json")).string());
}

constexpr const char* day_lists[] = {"session_holidays","session_corrections"};
bool is_day_list(const string& name) { return name == day_lists[0] || name == day_lists[1]; }
// The date in a row of one of them.
const string& date_of(const Value& row) { return row.items.empty() ? row.value : row.items.front().value; }

// What of `lower` still counts beside `upper`, whose word goes first, name by name.
Value under(const Value& lower, const Value& upper) {
    const auto says = [&](const char* name) { return !upper.get(name).null(); };
    std::set<string> gone;
    for (std::size_t i = 0; i < upper.keys.size(); ++i) if (!upper.items[i].null()) gone.insert(upper.keys[i]);
    const auto drop = [&](std::initializer_list<const char*> names) { gone.insert(names.begin(),names.end()); };
    // These names state one fact together. With the lower ones left beside it, a run would count by them.
    if (says("mintick")) drop({"pricescale","minmove","variable_tick_size"});
    if (says("variable_tick_size")) drop({"pricescale","minmove"});
    if (says("pricescale") && says("minmove")) drop({"mintick","variable_tick_size"});
    if (says("mincontract")) drop({"qty_step"});
    // A ticker belongs to its ID.
    const auto& id = lower.get(canonical_key);
    if (says(canonical_key) && !id.null() && id.value != upper.get(canonical_key).value) drop({"ticker"});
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
        else if (lower.keys[i] == "syminfo_metadata") item = under(item,upper); // the same names once more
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
    MarketProfile profile;
    profile.facts = under(facts,said);
    auto over = array();
    for (std::size_t i = 0; i < facts.keys.size(); ++i)
        if (profile.facts.get(facts.keys[i]).dump() != facts.items[i].dump()) over.items.emplace_back(facts.keys[i]);
    const char* const days = !said.get("session_holidays").null() ? "own"
        : profile.facts.get("session_holidays").items.empty() ? "none" : "profile";
    profile.told = object({{"name",name},{"words",head.get("name")},{"checked",head.get("checked")},
        {"days_off_until",head.get("days_off_until")},{"source",head.get("source")},{"sha256",sha(text)},
        {"set_over_it",over},{"days_off",days}});
    profile.noted = object({{"name",name},{"sha256",sha(text)},{"profile",head},{"syminfo",facts}});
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
    // The numbers in the table syminfo_metadata go before the same names beside it. Four names count beside it alone.
    const auto& table = record.get("syminfo_metadata");
    std::map<string,double> numbers;
    for (std::size_t i = 0; i < table.keys.size(); ++i) {
        const auto& name = table.keys[i];
        if (name == "mintick" || name == "pointvalue" || name == "qty_step" || name == "mincontract") continue;
        try {
            const auto number = as_number(table.items[i]);
            if (std::isfinite(number)) numbers[name] = number;
        } catch (const std::runtime_error&) {} // no number, and nothing else counts there
    }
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
        rows.items.push_back(value.substr(0,8)); // the date, also in front of its hours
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
    if (days == "profile") result.days_off_until = until;
    result.noted = profile.noted.dump();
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
    const auto own = file.empty() ? object() : under(read_symbol_file(file),said);
    auto record = own;
    if (!profile.empty()) {
        add_to(said,own);
        const auto chosen = market_profile(profile,said);
        add_to(record,chosen.facts);
        tell(chosen,result);
    }
    read_facts(record,result.facts);
    std::set<string> set;
    for (const auto& fact : result.facts) set.insert(fact.name);
    for (std::size_t i = 0; i < own.keys.size(); ++i) {
        const auto& name = own.keys[i];
        const auto& item = own.items[i];
        const bool says = !item.null() && !(item.kind == Value::Kind::String && item.value.empty());
        if (says && !set.count(name) && name != "syminfo_metadata" && !is_day_list(name)) result.unused.push_back(name);
    }
    return result;
}

string days_off_end(const string& profile, const string& until, int64_t last_bar_ms) {
    const std::time_t seconds = last_bar_ms / 1000 - (last_bar_ms % 1000 < 0);
    std::tm calendar{};
    char day[32];
    if (until.empty() || !::gmtime_r(&seconds,&calendar) || !std::strftime(day,sizeof day,"%Y-%m-%d",&calendar)
        || until >= day) return {};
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
                text += name + ": " + head.get("name").value + "; " + facts.get("session").value + " "
                    + facts.get("timezone").value + "; checked on " + head.get("checked").value + "; "
                    + (until.empty() ? "no days off" : "days off up to " + until) + "\n";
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
