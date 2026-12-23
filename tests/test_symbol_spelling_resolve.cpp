// A request of another symbol finds its installed data through one step from
// the string the script writes to an installed listing (resolve_symbol_key):
//
//   1. the listing is installed (its feed and its facts) under its full id and
//      the script writes the same id in small letters: the site reads that
//      feed's bars and that listing's facts, and syminfo keeps the spelling as
//      written. Red first: before the step, no feed is found under the written
//      string and the run stops on the missing feed;
//   2. the exact full id reads as before;
//   3. a prefixed spelling installed exactly as written reads as before;
//   4. a key that differs from an installed listing only in letter case is
//      refused by the feed door, the borrowed feed door and the facts door
//      (symbol_feeds_refused, reason listing_case_duplicate), and nothing is
//      installed; the exact installed key is still replaced as before;
//   5. the step on its own: the exact key, the full id in small letters, a
//      listing of facts only, a spelling without a prefix and an unknown
//      spelling;
//   6. a bare ticker in its listing's own letter case, on a chart that is
//      another listing of the ticker, reads the listing whose pro_name fact is
//      its own key: its bars and its facts, and syminfo keeps the spelling as
//      written. Red first: before the pro_name fact, no feed is found under the
//      bare spelling and the run stops on the missing feed;
//   7. the chart reads its bare ticker when it is the pro_name listing, and not
//      when it is another listing of the ticker;
//   8. with no pro_name anywhere the bare spelling stays as written and the
//      chart reads its bare ticker, as before;
//   9. a listing whose pro_name fact is not its own key is never picked;
//  10. two listings that each name themselves the pro_name listing of one
//      ticker are both installed, and a request of the bare ticker fails at
//      its site (symbol_feeds_refused, reason pro_name_listing_duplicate);
//  11. a bare key installed under its own spelling beside the pro_name listing
//      is allowed by the doors, and a request of it reads it (exact key first);
//  12. a chart whose tickerid is its own pro_name, both set through the string
//      setter, reads the chart's own series for a request of its bare ticker,
//      not the installed pro_name listing's;
//  13. asked while a request's payload runs, the chart's answer still comes
//      from the chart's tickerid and pro_name, not the requested symbol's;
//  14. the ticker of a requested symbol stands behind the first ':' of the
//      symbol, which data settings can stand around. Red first: it was what
//      stood behind the last ':' of the whole key;
//  15. a listing of two ':' is named neither by the text behind its last one,
//      which is no listing's ticker, nor by its ticker, which holds a prefix of
//      its own. Red first: the text behind the last ':' named it;
//  16. letter case tells two names without an exchange prefix apart as little as
//      two with one: a bare key and a bare ticker are found, a second listing of
//      the ticker and a second key are refused, and the chart knows its own
//      pro_name, whatever the letters. Red first: every letter had to fit, and
//      the run stopped on the missing feed.
//
// Synthetic values only.

// Include order is load-bearing: pineforge.h BEFORE engine.hpp keeps the
// per-strategy declarations visible (engine.hpp defines PINEFORGE_NO_STRATEGY_DECLS).
#include <pineforge/pineforge.h>
#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#if !defined(PINEFORGE_HAS_SYMBOL_FEED_V1) || !defined(PINEFORGE_HAS_SYMBOL_FACTS_V1) \
    || !defined(PINEFORGE_HAS_SYMBOL_FEED_BORROWED_V1)
#error "the symbol-data C ABI probes are missing"
#endif
#ifndef PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1
#error "the symbol key overload of register_security_eval is missing"
#endif

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;
const char* scenario = "initialization";

#define CHECK(expression)                                                      \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expression)) {                                                   \
            ++failures;                                                        \
            std::printf("FAIL [%s] line %d: %s\n", scenario, __LINE__,         \
                        #expression);                                          \
        }                                                                      \
    } while (false)

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
// Monday 2025-04-07 13:30Z, a weekday session open.
constexpr std::int64_t kFirstOpen = 1744032600000LL;

// The full id a listing is installed under in most scenarios.
constexpr const char* kFullId = "SYN:LISTING";
// Another listing of the same ticker, and the ticker itself.
constexpr const char* kOtherId = "ALT:LISTING";
constexpr const char* kTicker = "LISTING";

std::vector<Bar> daily_chart(int n) {
    std::vector<Bar> bars;
    std::int64_t t = kFirstOpen;
    for (int k = 0; bars.size() < static_cast<std::size_t>(n); t += kDay) {
        const std::int64_t days = t / kDay;
        const int weekday = static_cast<int>(((days % 7) + 7 + 3) % 7);  // 0 Monday
        if (weekday >= 5) continue;
        Bar bar{};
        bar.open = 12.0 + 0.1 * k;
        bar.high = bar.open + 0.3;
        bar.low = bar.open - 0.2;
        bar.close = bar.open + 0.05;
        bar.volume = 1000.0 + k;
        bar.timestamp = t;
        bars.push_back(bar);
        ++k;
    }
    return bars;
}

pf_strategy_t handle(BacktestEngine& engine) { return static_cast<void*>(&engine); }

void prime(BacktestEngine& engine) {
    engine.set_syminfo_timezone("America/New_York");
    engine.set_syminfo_session("0930-1600");
    engine.set_syminfo_type("stock");
    engine.set_syminfo_string("tickerid", "SYN:CHART");
}

// One daily bar per calendar day across the chart, each with its own close
// time and a close price of its own, so a value read names the bar it came from.
struct DailyFeed {
    std::vector<pf_bar_t> bars;
    std::vector<std::int64_t> closes;
    int size() const { return static_cast<int>(bars.size()); }
};

DailyFeed daily_feed(const std::vector<Bar>& chart, double first_price = 50.0) {
    DailyFeed feed;
    double price = first_price;
    for (auto t = kFirstOpen; t <= chart.back().timestamp; t += kDay) {
        feed.bars.push_back(pf_bar_t{price, price + 1.0, price - 1.0, price + 0.5, 9.0, t - kDay});
        feed.closes.push_back(t);
        price += 1.0;
    }
    return feed;
}

bool is_feed_close(const DailyFeed& feed, double value) {
    return std::any_of(feed.bars.begin(), feed.bars.end(),
                       [&](const pf_bar_t& bar) { return bar.close == value; });
}

// A strategy with one daily request of another symbol, spelled as `written`:
// it keeps every close the site reads and the requested context's syminfo.
class SpellingReader final : public source::PineStrategyHost {
public:
    explicit SpellingReader(std::string written) : written_(std::move(written)) {}
    std::vector<double> reads;
    SymInfo requested;
    std::vector<bool> answers_in_payload;  // chart_reads_bare_ticker() asked inside the payload
    void on_source_bar(const Bar&) override {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, written_, "1D", input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        reads.push_back(bar.close);
        requested = syminfo_;
#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
        answers_in_payload.push_back(chart_reads_bare_ticker());
#endif
    }
    std::size_t installed_feeds() const { return symbol_feeds_.size(); }
    std::size_t installed_facts() const { return symbol_facts_.size(); }
#ifdef PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1
    std::string resolve(const std::string& written) const { return resolve_symbol_key(written); }
#endif
#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
    bool reads_bare_ticker() const { return chart_reads_bare_ticker(); }
#endif

private:
    std::string written_;
};

// Installs a listing under `key` (its daily feed, its type and its tick), runs
// a script that writes `written`, and checks what the site read.
void reads_listing(const char* name, const char* key, const char* written,
                   const char* ticker) {
    scenario = name;
    const auto chart = daily_chart(6);
    const auto feed = daily_feed(chart);
    SpellingReader reader(written);
    prime(reader);
    const pf_strategy_t s = handle(reader);
    CHECK(strategy_set_symbol_feed(s, key, "1D", feed.bars.data(), feed.closes.data(),
                                   feed.size()) == 0);
    CHECK(strategy_set_symbol_facts(s, key, "type", "index") == 0);
    CHECK(strategy_set_symbol_facts(s, key, "mintick", "0.25") == 0);
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(reader.last_error().empty());
    if (!reader.last_error().empty())
        std::printf("  [%s] the run stopped: %s\n", name, reader.last_error().c_str());
    // The listing's own bars.
    CHECK(!reader.reads.empty());
    for (const double value : reader.reads) CHECK(is_feed_close(feed, value));
    // The listing's facts, and the spelling as the script wrote it.
    CHECK(reader.requested.type == "index");
    CHECK(reader.requested.mintick == 0.25);
    CHECK(reader.requested.tickerid == written);
    CHECK(reader.requested.ticker == ticker);
}

void written_in_small_letters() {
    reads_listing("full id written in small letters", kFullId, "syn:listing", "listing");
}

void written_exactly() {
    reads_listing("full id written exactly", kFullId, kFullId, "LISTING");
}

void installed_as_written() {
    reads_listing("prefixed spelling installed as written", "Syn:Listing", "Syn:Listing",
                  "Listing");
}

// The door's refusal as stored: its code, its one reason and its text.
void expect_case_refusal(const SpellingReader& host, const char* door) {
    const auto failure = run_failure_value_of(host);
    CHECK(failure.code == RunFailureCode::symbol_feeds_refused);
    CHECK(failure.args != nullptr
          && *failure.args == R"({"reason":"listing_case_duplicate"})");
    CHECK(host.last_error().rfind(door, 0) == 0);
    CHECK(host.last_error().find("is installed in other case") != std::string::npos);
}

void case_twins_refused() {
    scenario = "a key in other letter case";
    const auto chart = daily_chart(6);
    const auto feed = daily_feed(chart);
    {
        SpellingReader host(kFullId);
        const pf_strategy_t s = handle(host);
        CHECK(strategy_set_symbol_feed(s, kFullId, "1D", feed.bars.data(), feed.closes.data(),
                                       feed.size()) == 0);
        CHECK(strategy_set_symbol_feed(s, "syn:listing", "1D", feed.bars.data(),
                                       feed.closes.data(), feed.size()) == -1);
        expect_case_refusal(host, "strategy_set_symbol_feed: ");
        CHECK(strategy_set_symbol_feed_borrowed_v1(s, "SYN:listing", "1D", feed.bars.data(),
                                                   feed.closes.data(), feed.size()) == -1);
        expect_case_refusal(host, "strategy_set_symbol_feed_borrowed_v1: ");
        CHECK(strategy_set_symbol_facts(s, "Syn:Listing", "type", "index") == -1);
        expect_case_refusal(host, "strategy_set_symbol_facts: ");
        CHECK(host.installed_feeds() == 1);
        CHECK(host.installed_facts() == 0);
        // The exact installed key is replaced and given facts as before.
        CHECK(strategy_set_symbol_feed(s, kFullId, "1D", feed.bars.data(), feed.closes.data(),
                                       feed.size()) == 0);
        CHECK(strategy_set_symbol_facts(s, kFullId, "type", "index") == 0);
        CHECK(host.installed_feeds() == 1);
        CHECK(host.installed_facts() == 1);
    }
    {
        // Facts installed first: the feed door refuses the other letter case too.
        SpellingReader host(kFullId);
        const pf_strategy_t s = handle(host);
        CHECK(strategy_set_symbol_facts(s, kFullId, "type", "index") == 0);
        CHECK(strategy_set_symbol_feed(s, "syn:listing", "1D", feed.bars.data(),
                                       feed.closes.data(), feed.size()) == -1);
        expect_case_refusal(host, "strategy_set_symbol_feed: ");
        CHECK(host.installed_feeds() == 0);
        CHECK(host.installed_facts() == 1);
    }
}

void resolver_on_its_own() {
    scenario = "the step on its own";
#ifdef PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1
    const auto chart = daily_chart(2);
    const auto feed = daily_feed(chart);
    SpellingReader host(kFullId);
    const pf_strategy_t s = handle(host);
    CHECK(strategy_set_symbol_feed(s, kFullId, "1D", feed.bars.data(), feed.closes.data(),
                                   feed.size()) == 0);
    CHECK(strategy_set_symbol_facts(s, "SYN:FACTSONLY", "type", "index") == 0);
    CHECK(strategy_set_symbol_feed(s, "PLAINLISTING", "1D", feed.bars.data(),
                                   feed.closes.data(), feed.size()) == 0);
    CHECK(host.resolve(kFullId) == kFullId);                  // the exact key
    CHECK(host.resolve("syn:listing") == kFullId);            // the full id in small letters
    CHECK(host.resolve("syn:factsonly") == "SYN:FACTSONLY");  // a listing of facts only
    // expectation corrected: "plainlisting" -> "PLAINLISTING", because letter case
    // never matters in a symbol's name (docs/pages/mtf.md, "Another symbol's bars").
    CHECK(host.resolve("plainlisting") == "PLAINLISTING");
    CHECK(host.resolve("syn:unlisted") == "syn:unlisted");    // no listing: as written
    CHECK(host.resolve("").empty());
    // Reading changes nothing.
    CHECK(host.installed_feeds() == 2);
    CHECK(host.installed_facts() == 1);
#else
    const bool resolver_probe_defined = false;
    CHECK(resolver_probe_defined);
#endif
}

// Installs a listing under `key`: its daily feed, its type and, when given,
// its pro_name fact.
void install_listing(pf_strategy_t s, const char* key, const DailyFeed& feed,
                     const char* type, const char* pro_name) {
    CHECK(strategy_set_symbol_feed(s, key, "1D", feed.bars.data(), feed.closes.data(),
                                   feed.size()) == 0);
    CHECK(strategy_set_symbol_facts(s, key, "type", type) == 0);
    if (pro_name != nullptr) CHECK(strategy_set_symbol_facts(s, key, "pro_name", pro_name) == 0);
}

// The chart's own listing: its syminfo tickerid and its pro_name.
void chart_listing(pf_strategy_t s, const char* tickerid, const char* pro_name) {
    CHECK(strategy_set_syminfo_string(s, "tickerid", tickerid) == 0);
    CHECK(strategy_set_syminfo_string(s, "pro_name", pro_name) == 0);
}

void run_daily(SpellingReader& reader, const std::vector<Bar>& chart) {
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    if (!reader.last_error().empty())
        std::printf("  [%s] the run stopped: %s\n", scenario, reader.last_error().c_str());
}

void bare_ticker_reads_its_pro_name_listing() {
    scenario = "a bare ticker on another listing's chart";
    const auto chart = daily_chart(6);
    const auto pro_name_feed = daily_feed(chart);
    const auto other_feed = daily_feed(chart, 500.0);
    SpellingReader reader(kTicker);
    prime(reader);
    const pf_strategy_t s = handle(reader);
    chart_listing(s, kOtherId, kFullId);
    install_listing(s, kFullId, pro_name_feed, "index", kFullId);
    install_listing(s, kOtherId, other_feed, "fund", kFullId);
    run_daily(reader, chart);
    CHECK(reader.last_error().empty());
    // The pro_name listing's bars and facts, not those of the chart's listing.
    CHECK(!reader.reads.empty());
    for (const double value : reader.reads) CHECK(is_feed_close(pro_name_feed, value));
    CHECK(reader.requested.type == "index");
    // The spelling as the script wrote it.
    CHECK(reader.requested.tickerid == kTicker);
    CHECK(reader.requested.ticker == kTicker);
}

void chart_reads_its_bare_ticker() {
    scenario = "the chart's own bare ticker";
#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
    SpellingReader pro_name_chart(kTicker);
    chart_listing(handle(pro_name_chart), kFullId, kFullId);
    CHECK(pro_name_chart.reads_bare_ticker());
    SpellingReader other_chart(kTicker);
    chart_listing(handle(other_chart), kOtherId, kFullId);
    CHECK(!other_chart.reads_bare_ticker());
#else
    const bool pro_name_probe_defined = false;
    CHECK(pro_name_probe_defined);
#endif
}

void without_pro_name_as_before() {
    scenario = "no pro_name anywhere";
#if defined(PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1) && defined(PINEFORGE_HAS_SYMBOL_PRO_NAME_V1)
    const auto chart = daily_chart(2);
    const auto feed = daily_feed(chart);
    SpellingReader host(kTicker);
    prime(host);
    const pf_strategy_t s = handle(host);
    install_listing(s, kFullId, feed, "index", nullptr);
    install_listing(s, kOtherId, feed, "fund", nullptr);
    CHECK(host.resolve(kTicker) == kTicker);  // as written: no listing is named
    CHECK(host.reads_bare_ticker());          // the chart names no pro_name
#else
    const bool pro_name_probe_defined = false;
    CHECK(pro_name_probe_defined);
#endif
}

void only_its_own_pro_name_is_reached() {
    scenario = "a listing that is not its own pro_name";
#ifdef PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1
    const auto chart = daily_chart(2);
    const auto feed = daily_feed(chart);
    {
        // Beside the pro_name listing, an unmarked listing of the same ticker
        // is no second candidate.
        SpellingReader host(kTicker);
        const pf_strategy_t s = handle(host);
        install_listing(s, kFullId, feed, "index", kFullId);
        install_listing(s, kOtherId, feed, "fund", nullptr);
        CHECK(host.resolve(kTicker) == kFullId);
    }
    {
        // On its own, neither an unmarked listing nor one whose pro_name names
        // another listing is reached.
        SpellingReader host(kTicker);
        const pf_strategy_t s = handle(host);
        install_listing(s, kOtherId, feed, "fund", nullptr);
        CHECK(host.resolve(kTicker) == kTicker);
        CHECK(strategy_set_symbol_facts(s, kOtherId, "pro_name", kFullId) == 0);
        CHECK(host.resolve(kTicker) == kTicker);
    }
#else
    const bool resolver_probe_defined = false;
    CHECK(resolver_probe_defined);
#endif
}

// pine_ticker_id.hpp: the symbol inside the data settings first, then the first ':'.
void ticker_behind_the_first_colon() {
    constexpr const char* two = "SYN:TWO:PARTS";
    constexpr const char* extended = R"(={"session":"extended","symbol":"SYN:LISTING"})";
    reads_listing("a symbol with two colons", two, two, "TWO:PARTS");
    reads_listing("an id with data settings", extended, extended, "LISTING");
    scenario = "the ticker of a listing with two colons";
#ifdef PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1
    const auto feed = daily_feed(daily_chart(2));
    SpellingReader host(two);
    install_listing(handle(host), two, feed, "index", two);
    CHECK(host.resolve("PARTS") == "PARTS");
    CHECK(host.resolve("TWO:PARTS") == "TWO:PARTS");
#else
    const bool resolver_probe_defined = false;
    CHECK(resolver_probe_defined);
#endif
}

void two_pro_name_listings_refuse_the_request() {
    scenario = "two pro_name listings of one ticker";
    const auto chart = daily_chart(6);
    const auto first = daily_feed(chart);
    const auto second = daily_feed(chart, 500.0);
    SpellingReader reader(kTicker);
    prime(reader);
    const pf_strategy_t s = handle(reader);
    // Installing both is allowed: each can be requested by its full id.
    install_listing(s, kFullId, first, "index", kFullId);
    install_listing(s, kOtherId, second, "fund", kOtherId);
    CHECK(reader.installed_feeds() == 2);
    CHECK(reader.installed_facts() == 2);
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    // The request of the bare ticker fails at its site: no pick by install order.
    const auto failure = run_failure_value_of(reader);
    CHECK(failure.code == RunFailureCode::symbol_feeds_refused);
    CHECK(failure.args != nullptr
          && *failure.args == R"({"reason":"pro_name_listing_duplicate"})");
    CHECK(reader.last_error().find("symbol 'LISTING'") != std::string::npos);
    CHECK(reader.reads.empty());
#ifdef PINEFORGE_HAS_SYMBOL_KEY_RESOLVE_V1
    CHECK(reader.resolve(kTicker) == kTicker);
    CHECK(reader.resolve(kFullId) == kFullId);
    CHECK(reader.resolve(kOtherId) == kOtherId);
#endif
}

void bare_key_installed_exactly_comes_first() {
    scenario = "a bare key installed beside its pro_name listing";
    const auto chart = daily_chart(6);
    const auto pro_name_feed = daily_feed(chart);
    const auto bare_feed = daily_feed(chart, 500.0);
    SpellingReader reader(kTicker);
    prime(reader);
    const pf_strategy_t s = handle(reader);
    install_listing(s, kFullId, pro_name_feed, "index", kFullId);
    // Installed under its own spelling: the doors refuse a key in other letter
    // case, never this one.
    install_listing(s, kTicker, bare_feed, "fund", nullptr);
    CHECK(reader.installed_feeds() == 2);
    CHECK(reader.installed_facts() == 2);
    run_daily(reader, chart);
    CHECK(reader.last_error().empty());
    // The exact key first.
    CHECK(!reader.reads.empty());
    for (const double value : reader.reads) CHECK(is_feed_close(bare_feed, value));
    CHECK(reader.requested.type == "fund");
}

void bare_names_in_other_letter_case() {
    reads_listing("a bare key written in small letters", kTicker, "listing", "listing");
    const auto chart = daily_chart(6);
    const auto feed = daily_feed(chart);
    const auto second = daily_feed(chart, 500.0);
    {
        // On another listing's chart; the pro_name listing names itself in small letters.
        scenario = "a bare ticker written in small letters";
        SpellingReader reader("listing");
        prime(reader);
        const pf_strategy_t s = handle(reader);
        chart_listing(s, kOtherId, kFullId);
        install_listing(s, kFullId, feed, "index", "syn:listing");
        run_daily(reader, chart);
        CHECK(reader.last_error().empty());
        CHECK(!reader.reads.empty());
        for (const double value : reader.reads) CHECK(is_feed_close(feed, value));
        CHECK(reader.requested.tickerid == "listing");
    }
    {
        scenario = "two pro_name listings of a bare ticker in small letters";
        SpellingReader reader("listing");
        prime(reader);
        const pf_strategy_t s = handle(reader);
        install_listing(s, kFullId, feed, "index", kFullId);
        install_listing(s, kOtherId, second, "fund", kOtherId);
        reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
                   MagnifierDistribution::ENDPOINTS);
        const auto failure = run_failure_value_of(reader);
        CHECK(failure.code == RunFailureCode::symbol_feeds_refused);
        CHECK(failure.args != nullptr
              && *failure.args == R"({"reason":"pro_name_listing_duplicate"})");
        CHECK(reader.reads.empty());
    }
    {
        scenario = "a bare key in other letter case";
        SpellingReader host(kTicker);
        const pf_strategy_t s = handle(host);
        CHECK(strategy_set_symbol_feed(s, kTicker, "1D", feed.bars.data(), feed.closes.data(),
                                       feed.size()) == 0);
        CHECK(strategy_set_symbol_feed(s, "listing", "1D", feed.bars.data(), feed.closes.data(),
                                       feed.size()) == -1);
        expect_case_refusal(host, "strategy_set_symbol_feed: ");
        CHECK(strategy_set_symbol_feed_borrowed_v1(s, "Listing", "1D", feed.bars.data(),
                                                   feed.closes.data(), feed.size()) == -1);
        expect_case_refusal(host, "strategy_set_symbol_feed_borrowed_v1: ");
        CHECK(strategy_set_symbol_facts(s, "listing", "type", "index") == -1);
        expect_case_refusal(host, "strategy_set_symbol_facts: ");
        CHECK(host.installed_feeds() == 1);
        CHECK(host.installed_facts() == 0);
    }
#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
    scenario = "the chart's pro_name in small letters";
    SpellingReader pro_name_chart(kTicker);
    chart_listing(handle(pro_name_chart), kFullId, "syn:listing");
    CHECK(pro_name_chart.reads_bare_ticker());
#endif
}

#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
// A request of the bare ticker placed as generated code places it: on the
// chart's own series when the chart reads its bare ticker, else as a request
// of another symbol.
class BareTickerReader final : public source::PineStrategyHost {
public:
    std::vector<double> reads;
    void on_source_bar(const Bar&) override {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (chart_reads_bare_ticker())
            register_security_eval(0, "D", input_tf_, false, false);
        else
            register_security_eval(0, std::string(kTicker), "1D", input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { reads.push_back(bar.close); }
};

bool is_chart_close(const std::vector<Bar>& chart, double value) {
    return std::any_of(chart.begin(), chart.end(),
                       [&](const Bar& bar) { return bar.close == value; });
}
#endif

void chart_tickerid_is_its_pro_name() {
    scenario = "the chart's tickerid is its pro_name";
#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
    const auto chart = daily_chart(6);
    const auto listing_feed = daily_feed(chart);
    BareTickerReader reader;
    prime(reader);
    const pf_strategy_t s = handle(reader);
    // The chart's tickerid, then its pro_name, as the harness sets them.
    chart_listing(s, kFullId, kFullId);
    // The pro_name listing is installed too: its bars are not the chart's.
    install_listing(s, kFullId, listing_feed, "index", kFullId);
    reader.run(chart.data(), static_cast<int>(chart.size()), "D", "D", false, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(reader.last_error().empty());
    if (!reader.last_error().empty())
        std::printf("  [%s] the run stopped: %s\n", scenario, reader.last_error().c_str());
    // The chart's own series.
    CHECK(!reader.reads.empty());
    for (const double value : reader.reads) {
        CHECK(is_chart_close(chart, value));
        CHECK(!is_feed_close(listing_feed, value));
    }
#else
    const bool pro_name_probe_defined = false;
    CHECK(pro_name_probe_defined);
#endif
}

// While a request's payload runs, syminfo_ is the requested symbol's: the
// chart's answer must still come from the chart's tickerid and pro_name.
void asked_inside_a_request_payload() {
    scenario = "the chart's answer inside a request's payload";
#ifdef PINEFORGE_HAS_SYMBOL_PRO_NAME_V1
    const auto chart = daily_chart(6);
    const auto feed = daily_feed(chart);
    {
        // The chart is the pro_name listing; the request names another listing.
        SpellingReader reader(kOtherId);
        prime(reader);
        const pf_strategy_t s = handle(reader);
        chart_listing(s, kFullId, kFullId);
        install_listing(s, kOtherId, feed, "fund", kFullId);
        run_daily(reader, chart);
        CHECK(reader.last_error().empty());
        CHECK(reader.requested.tickerid == kOtherId);  // the payload ran as the requested symbol
        CHECK(!reader.answers_in_payload.empty());
        for (const bool answer : reader.answers_in_payload) CHECK(answer);
        CHECK(reader.reads_bare_ticker());
    }
    {
        // The chart is another listing; the request names the pro_name listing.
        SpellingReader reader(kFullId);
        prime(reader);
        const pf_strategy_t s = handle(reader);
        chart_listing(s, kOtherId, kFullId);
        install_listing(s, kFullId, feed, "index", kFullId);
        run_daily(reader, chart);
        CHECK(reader.last_error().empty());
        CHECK(reader.requested.tickerid == kFullId);
        CHECK(!reader.answers_in_payload.empty());
        for (const bool answer : reader.answers_in_payload) CHECK(!answer);
        CHECK(!reader.reads_bare_ticker());
    }
#else
    const bool pro_name_probe_defined = false;
    CHECK(pro_name_probe_defined);
#endif
}

}  // namespace

int main() {
    written_in_small_letters();
    written_exactly();
    installed_as_written();
    case_twins_refused();
    resolver_on_its_own();
    bare_ticker_reads_its_pro_name_listing();
    chart_reads_its_bare_ticker();
    without_pro_name_as_before();
    only_its_own_pro_name_is_reached();
    two_pro_name_listings_refuse_the_request();
    bare_key_installed_exactly_comes_first();
    bare_names_in_other_letter_case();
    chart_tickerid_is_its_pro_name();
    asked_inside_a_request_payload();
    ticker_behind_the_first_colon();
    std::printf("test_symbol_spelling_resolve: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
