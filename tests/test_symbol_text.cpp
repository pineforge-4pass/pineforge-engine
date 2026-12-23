// A script reads every text that was declared for its symbol by its name: the
// ones that the engine works with and the ones that only the script knows. A
// name without a text is na.
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>

using namespace pineforge;

namespace {
int failures = 0;
#define CHECK(expr, name) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL %d: %s: %s\n", __LINE__, (name), #expr); ++failures; } } while (false)

struct Host : source::PineStrategyHost {
    std::string read;
    void on_source_bar(const Bar&) override { read = get_syminfo_text("sector"); }
    std::string text(const char* name) const { return get_syminfo_text(name); }
    const SymInfo& symbol() const { return syminfo_; }
};

int set(Host& host, const char* name, const char* text) {
    return strategy_set_syminfo_string(static_cast<BacktestEngine*>(&host), name, text);
}

void a_name_of_the_script() {
    Host host;
    CHECK(is_na(host.text("sector")), "before");
    CHECK(set(host, "sector", "Paper goods") == 0, "set");
    CHECK(set(host, "sector", "") == -1, "empty");
    CHECK(host.text("sector") == "Paper goods", "after");
    CHECK(is_na(host.text("industry")), "another name");
}

void a_name_of_the_engine() {
    const struct {
        const char* name;
        std::string SymInfo::*member;
        const char* text;
    } known[] = {
        {"ticker", &SymInfo::ticker, "LANTERN"},
        {"tickerid", &SymInfo::tickerid, "TEST:LANTERN"},
        {"type", &SymInfo::type, "stock"},
        {"currency", &SymInfo::currency, "EUR"},
        {"basecurrency", &SymInfo::basecurrency, "JPY"},
        {"description", &SymInfo::description, "Paper lanterns"},
        {"country", &SymInfo::country, "NL"},
        {"volumetype", &SymInfo::volumetype, "tick"},
        {"timezone", &SymInfo::timezone, "Etc/GMT-3"},
        {"session", &SymInfo::session, "0930-1600"},
        {"session_kind", &SymInfo::session_kind, "extended"},
        {"regular_hours", &SymInfo::regular_hours, "0930-1600"},
        {"extended_hours", &SymInfo::extended_hours, "0400-2000"},
    };
    Host host;
    for (const auto& row : known) {
        CHECK(set(host, row.name, row.text) == 0, row.name);
        CHECK(host.symbol().*row.member == row.text, row.name);
        CHECK(host.text(row.name) == row.text, row.name);
    }
    CHECK(set(host, "pro_name", "MAIN:LANTERN") == 0, "pro_name");
    CHECK(host.text("pro_name") == "MAIN:LANTERN", "pro_name");
}

void a_name_without_a_text() {
    Host host;
    for (const char* name : {"basecurrency", "description", "country", "regular_hours",
                             "extended_hours", "pro_name"})
        CHECK(is_na(host.text(name)), name);
}

// Each of these has a setter of its own.
void a_number_or_a_list() {
    Host host;
    for (const char* name : {"mintick", "pointvalue", "qty_step", "session_corrections",
                             "session_holidays"}) {
        CHECK(set(host, name, "1") == -1, name);
        CHECK(is_na(host.text(name)), name);
    }
}

std::uint64_t run_with(const char* sector) {
    const Bar bars[] = {{100, 101, 99, 100, 1, 0}, {100, 101, 99, 100, 1, 60000}};
    Host host;
    CHECK(set(host, "sector", sector) == 0, sector);
    host.run(bars, 2, "1", "1");
    CHECK(host.last_error().empty(), sector);
    CHECK(host.read == sector, sector);
    return host.broker_state_hash();
}
} // namespace

int main() {
    a_name_of_the_script();
    a_name_of_the_engine();
    a_name_without_a_text();
    a_number_or_a_list();
    CHECK(run_with("Paper goods") != run_with("Glass goods"), "state hash");
    return failures != 0;
}
