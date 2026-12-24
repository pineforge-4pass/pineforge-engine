// A script reads the texts and the numbers of its trades where they lie (lent_text.hpp). These checks hold
// that it gets the same bytes as from the getters that hand out a text of its own: with the rows at hand, with
// more rows than fit there one for one, with rows given up, and without room for any of them. And that a walk
// over the trades makes no text anew and looks up no row that is at hand.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/str_utils.hpp>

#include "../src/retired_trade_history_read.hpp"
#include "global_allocation_replacement.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pineforge::detail {
struct TradeLedgerStorageProbe {
    static void retire(TradeLedger& ledger) { ledger.set_history_retirement(true); }
    static void release(TradeLedger& ledger) { ledger.release(); }
};
} // namespace pineforge::detail

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
using Probe = detail::TradeLedgerStorageProbe;
using Size = std::size_t;
using Rows = std::vector<Trade>;

constexpr Size page = 256;
constexpr Size held = TradeLedger::kCacheStringBytes; // so many bytes of a row's four texts lie with it

int checks = 0, failures = 0;
void check(bool ok, const char* what, Size row = 0) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("FAIL %s, row %zu\n", what, row);
}

struct Reader final : Host {
    Reader() { trades_.set_scratch_directory("."); }
    void on_source_bar(const Bar&) override {}
    TradeLedger& ledger() { return trades_; }

    using Host::closed_trade_entry_id, Host::closed_trade_entry_id_text;
    using Host::closed_trade_entry_comment, Host::closed_trade_entry_comment_text;
    using Host::closed_trade_exit_id, Host::closed_trade_exit_id_text;
    using Host::closed_trade_exit_comment, Host::closed_trade_exit_comment_text;
    using Host::closed_trade_profit, Host::closed_trade_profit_percent, Host::closed_trade_commission;
    using Host::closed_trade_entry_price, Host::closed_trade_exit_price, Host::closed_trade_size;
    using Host::closed_trade_max_runup, Host::closed_trade_max_runup_percent;
    using Host::closed_trade_max_drawdown, Host::closed_trade_max_drawdown_percent;
    using Host::closed_trade_entry_bar_index, Host::closed_trade_exit_bar_index;
};

struct Text {
    const char* name;
    std::string Trade::*booked;
    std::string (Reader::*own)(int) const;
    LentText (Reader::*lent)(int) const;
};
const Text texts[] = {
    {"entry id", &Trade::entry_id, &Reader::closed_trade_entry_id, &Reader::closed_trade_entry_id_text},
    {"entry comment", &Trade::entry_comment, &Reader::closed_trade_entry_comment,
     &Reader::closed_trade_entry_comment_text},
    {"exit id", &Trade::exit_id, &Reader::closed_trade_exit_id, &Reader::closed_trade_exit_id_text},
    {"exit comment", &Trade::exit_comment, &Reader::closed_trade_exit_comment,
     &Reader::closed_trade_exit_comment_text},
};

std::string letters(Size length, Size first) {
    std::string text(length, ' ');
    for (Size i = 0; i < length; ++i) text[i] = static_cast<char>('a' + (first + i * 7) % 26);
    return text;
}

// One text of each row has the length in question. The other three are short or empty.
Trade row(Size n) {
    constexpr Size lengths[] = {0, 1, 4, 8, 15, 16, 17, 40, held, held + 1, 5000};
    constexpr Size kinds = sizeof lengths / sizeof *lengths;
    Trade trade{};
    trade.entry_time = 1'700'000'000'000 + static_cast<std::int64_t>(n) * 60'000;
    trade.exit_time = trade.entry_time + 60'000;
    trade.entry_price = 100.0 + 0.25 * static_cast<double>(n % 50);
    trade.exit_price = 101.0 + 0.5 * static_cast<double>(n % 7);
    trade.qty = 0.5 * static_cast<double>(1 + n % 5);
    trade.pnl = n % 3 == 0 ? 0.0 : (n % 3 == 1 ? -1.5 : 2.5);
    trade.pnl_pct = trade.pnl / trade.entry_price;
    trade.is_long = n % 2 == 0;
    trade.entry_bar_index = static_cast<int>(n);
    trade.exit_bar_index = static_cast<int>(n) + 1;
    trade.max_runup = static_cast<double>(n % 11) + 0.5;
    trade.max_drawdown = static_cast<double>(n % 13) + 0.25;
    trade.commission = 0.125 * static_cast<double>(n % 9);
    if (n % 4 == 3) {
        trade.sampled_max_runup_pct = 3.0;
        trade.sampled_max_drawdown_pct = 4.0;
    }
    const Size at = n / kinds;
    if (at / 4 % 2 == 0)
        for (const auto& text : texts) trade.*text.booked = letters(1 + n % 3, n);
    trade.*texts[at % 4].booked = letters(lengths[n % kinds], n);
    if (n % 5 == 4 && trade.exit_id.size() > 1) trade.exit_id[1] = '\0';
    return trade;
}

void book(Reader& host, Rows& rows, Size count) {
    for (const Size end = rows.size() + count; rows.size() < end;) {
        rows.push_back(row(rows.size()));
        host.ledger().push_back(rows.back());
    }
}

template<class Read>
bool refused(Read read) {
    try { (void)read(); }
    catch (const detail::RetiredTradeHistoryRead&) { return true; }
    return false;
}

bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

void same_text(const LentText& lent, const std::string& own, const std::string& expected, const char* name, Size i) {
    check(own == expected, name, i);
    check(lent.size() == expected.size() && std::memcmp(lent.data(), expected.data(), expected.size()) == 0, name, i);
    check(lent == expected && expected == lent && !(lent != expected) && std::string(lent) == expected, name, i);
    check(is_na(lent) == is_na(expected), name, i);
    check(lent != expected + "x" && std::string_view(expected + "x") != lent, name, i);
    if (expected.empty()) return;
    auto other = expected;
    other.back() ^= 1;
    check(lent != other && other != lent && !(lent == other), name, i);
}

// The first round brings the rows in, the second finds them there.
void same_texts(const Reader& host, const Rows& rows, Size first = 0) {
    for (int round = 0; round < 2; ++round)
        for (Size i = first; i < rows.size(); ++i)
            for (const auto& text : texts) {
                const int index = static_cast<int>(i);
                const auto& booked = rows[i].*text.booked;
                // Without a comment an entry shows its name.
                const bool named = text.booked == &Trade::entry_comment && booked.empty();
                same_text((host.*text.lent)(index), (host.*text.own)(index), named ? rows[i].entry_id : booked,
                          text.name, i);
            }
    for (const int index : {-1, static_cast<int>(rows.size()), std::numeric_limits<int>::max()})
        for (const auto& text : texts)
            same_text((host.*text.lent)(index), (host.*text.own)(index), {}, text.name, rows.size());
    if (first == 0)
        for (const auto& text : texts)
            same_text((host.*text.lent)(na<int>()), (host.*text.own)(na<int>()), (host.*text.own)(0), text.name, 0);
}

// Two reads of a text that is lent show the same place. A copy has a place of its own.
bool lies_there(const Reader& host, const Text& text, Size i) {
    const auto one = (host.*text.lent)(static_cast<int>(i)), two = (host.*text.lent)(static_cast<int>(i));
    return one.data() == two.data();
}

void where_they_lie(const Reader& host, const Rows& rows, bool at_hand, Size first = 0) {
    for (Size i = first; i < rows.size(); ++i) {
        const auto& trade = rows[i];
        const Size bytes = trade.entry_id.size() + trade.entry_comment.size() + trade.exit_id.size()
            + trade.exit_comment.size();
        for (const auto& text : texts)
            if (!(host.*text.own)(static_cast<int>(i)).empty())
                check(lies_there(host, text, i) == (at_hand && bytes <= held), at_hand ? "lent" : "copied", i);
    }
}

void rows_at_hand() {
    Reader host;
    Rows rows;
    book(host, rows, 2 * page + 9);
    same_texts(host, rows);
    where_they_lie(host, rows, true);
    // Another text in an old row.
    rows[5].entry_id = "another name";
    rows[5].exit_comment.clear();
    host.ledger().replace(5, rows[5]);
    book(host, rows, 3);
    same_texts(host, rows);
    // Rows are cut off, and others take their numbers.
    rows.resize(page + 3);
    host.ledger().resize(rows.size());
    same_texts(host, rows);
    book(host, rows, 40);
    same_texts(host, rows);
    where_they_lie(host, rows, true);
}

void more_rows_than_fit() {
    Reader host;
    host.ledger().set_cache_rows(2 * page);
    Rows rows;
    book(host, rows, page);
    same_texts(host, rows);
    where_they_lie(host, rows, true);
    // A script holds a text while a page of further trades is booked.
    std::vector<LentText> kept;
    for (Size i = 0; i < rows.size(); ++i) kept.push_back(host.closed_trade_entry_id_text(static_cast<int>(i)));
    book(host, rows, page);
    for (Size i = 0; i < kept.size(); ++i) check(kept[i] == rows[i].entry_id, "kept over bookings", i);
    // From here on a place isn't promised any more.
    same_texts(host, rows);
    where_they_lie(host, rows, false);
    kept.clear();
    for (Size i = 0; i < rows.size(); ++i) kept.push_back(host.closed_trade_entry_id_text(static_cast<int>(i)));
    book(host, rows, 3 * page);
    same_texts(host, rows);
    where_they_lie(host, rows, false);
    for (Size i = 0; i < kept.size(); ++i) check(kept[i] == rows[i].entry_id, "copy kept over bookings", i);
}

void rows_given_up() {
    Reader host;
    Probe::retire(host.ledger());
    Rows rows;
    book(host, rows, page + 40);
    same_texts(host, rows);
    where_they_lie(host, rows, false);
    auto kept = host.closed_trade_entry_id_text(6);
    host.ledger().seal(page);
    check(kept == rows[6].entry_id, "kept behind its row", 6);
    book(host, rows, 5);
    same_texts(host, rows, page);
    for (const int index : {3, static_cast<int>(page) - 1, na<int>()})
        for (const auto& text : texts)
            check(refused([&] { return (host.*text.lent)(index); }), "a row given up is refused");

    Reader released;
    Rows others;
    book(released, others, 12);
    same_texts(released, others);
    Probe::release(released.ledger());
    for (const int index : {3, -1, 12})
        for (const auto& text : texts)
            check(refused([&] { return (released.*text.lent)(index); }), "a released row is refused");
}

// What a row at hand says is what the ledger finds without any page.
void the_numbers() {
    Reader host, bare;
    bare.ledger().set_cache_rows(0);
    Rows rows, same;
    book(host, rows, page + 30);
    book(bare, same, page + 30);
    same_texts(bare, same);
    where_they_lie(bare, same, false);
    double (Reader::*const numbers[])(int) const = {
        &Reader::closed_trade_profit, &Reader::closed_trade_profit_percent, &Reader::closed_trade_commission,
        &Reader::closed_trade_entry_price, &Reader::closed_trade_exit_price, &Reader::closed_trade_size,
        &Reader::closed_trade_max_runup, &Reader::closed_trade_max_runup_percent,
        &Reader::closed_trade_max_drawdown, &Reader::closed_trade_max_drawdown_percent};
    int (Reader::*const bars[])(int) const = {&Reader::closed_trade_entry_bar_index,
                                              &Reader::closed_trade_exit_bar_index};
    std::vector<int> indices{-1, na<int>(), std::numeric_limits<int>::max()};
    for (Size i = 0; i <= rows.size(); ++i) indices.push_back(static_cast<int>(i));
    for (const int index : indices) {
        const auto at = static_cast<Size>(index);
        for (const auto number : numbers)
            check(same_bits((host.*number)(index), (bare.*number)(index)), "number at hand", at);
        for (const auto bar : bars) check((host.*bar)(index) == (bare.*bar)(index), "bar at hand", at);
        if (at >= rows.size()) continue;
        check(same_bits(host.closed_trade_profit(index), rows[at].pnl), "profit", at);
        check(same_bits(host.closed_trade_commission(index), rows[at].commission), "commission", at);
        check(same_bits(host.closed_trade_entry_price(index), rows[at].entry_price), "entry price", at);
        check(same_bits(host.closed_trade_max_drawdown(index), rows[at].max_drawdown), "drawdown", at);
        check(host.closed_trade_exit_bar_index(index) == rows[at].exit_bar_index, "exit bar", at);
    }
    check(host.closed_trade_count() == rows.size() && Reader().closed_trade_count() == 0, "number of trades");
}

// All texts here are too long to lie in a std::string itself.
void a_walk_makes_nothing() {
    Reader host;
    const Size count = page + 44;
    for (Size n = 0; n < count; ++n) {
        auto trade = row(n);
        trade.entry_id = n % 2 ? "a name of the odd entries" : "a name of the even entries";
        trade.entry_comment = letters(20, n);
        trade.exit_id = letters(16, n);
        trade.exit_comment = "a comment of the exit";
        host.ledger().push_back(trade);
    }
    // The first walk brings the rows in.
    for (Size n = 0; n < count; ++n) (void)host.closed_trade_entry_id_text(static_cast<int>(n));
    const auto walk = [&](auto entry_id, auto exit_comment) {
        const auto looks = host.ledger().read_cache_stats().lookup_probe_count;
        const auto made = global_allocation::allocations;
        Size odd = 0, found = 0;
        for (Size n = 0; n < count; ++n) {
            const int index = static_cast<int>(n);
            odd += (host.*entry_id)(index) == std::string_view("a name of the odd entries");
            found += (host.*exit_comment)(index).find("the exit") != std::string::npos;
        }
        const auto strings = global_allocation::allocations - made;
        check(odd == count / 2 && found == count, "both texts of every trade");
        return std::pair<Size, Size>(strings, host.ledger().read_cache_stats().lookup_probe_count - looks);
    };
    // A text of its own is one string for each read, and each read is a look.
    const auto own = walk(&Reader::closed_trade_entry_id, &Reader::closed_trade_exit_comment);
    check(own.first >= 2 * count && own.second == 2 * count, "the control counts strings and looks");
    const auto lent = walk(&Reader::closed_trade_entry_id_text, &Reader::closed_trade_exit_comment_text);
    check(lent.first == 0, "a lent text makes no string");
    check(lent.second == 0, "a row at hand is no look");

    const auto looks = host.ledger().read_cache_stats().lookup_probe_count;
    double sum = 0.0;
    for (Size n = 0; n < host.closed_trade_count(); ++n) {
        const int index = static_cast<int>(n);
        sum += host.closed_trade_profit(index) + host.closed_trade_entry_price(index) + host.closed_trade_size(index)
            + host.closed_trade_exit_bar_index(index);
    }
    check(sum > 0 && host.ledger().read_cache_stats().lookup_probe_count == looks, "a number at hand is no look");
}

// Lots with names and comments of several lengths, and a few of them closed again.
struct Lots final : Host {
    Size lots_read = 0, closed_read = 0, strings = 0;

    explicit Lots(bool pages) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e6;
        config.pyramiding = 100;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        if (pages) return;
        auto policy = cache_policy_config();
        policy.ledger_rows = CacheCapacity{0};
        set_cache_policy(policy);
    }

    static std::string name(int bar) {
        constexpr Size lengths[] = {4, 15, 16, held + 1};
        return letters(lengths[bar % 4], static_cast<Size>(bar % 4));
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        look();
        if (bar % 16 == 13) strategy_close(name(2), "a comment of the close");
        else if (bar % 16 == 15) strategy_close_all();
        else strategy_entry(name(bar), bar % 32 < 16, na<double>(), na<double>(), 1,
                            bar % 3 ? letters(static_cast<Size>(3 + bar % 30), 2) : std::string());
    }

    void look() {
        const int open = position_side_ == PositionSide::FLAT ? 0 : static_cast<int>(pyramid_entries_.raw().size());
        for (const int index : {-1, na<int>(), open}) same_lot(index);
        for (int index = 0; index < open; ++index, ++lots_read) same_lot(index);
        same_text(position_entry_name_text(), position_entry_name(),
                  open ? open_trade_entry_id(open - 1) : std::string(), "position entry name", 0);
        const int closed = static_cast<int>(closed_trade_count());
        for (int index = 0; index < closed; ++index, ++closed_read) {
            const auto at = static_cast<Size>(index);
            const auto trade = closed_trade(at);
            check(closed_trade_entry_time(index) == trade.entry_time, "entry time", at);
            check(closed_trade_exit_time(index) == trade.exit_time, "exit time", at);
            same_text(closed_trade_entry_id_text(index), closed_trade_entry_id(index), trade.entry_id, "entry id", at);
            same_text(closed_trade_exit_comment_text(index), closed_trade_exit_comment(index), trade.exit_comment,
                      "exit comment", at);
        }
        check(is_na(closed_trade_entry_time(-1)) && is_na(closed_trade_exit_time(closed)), "no trade, no time");
        const auto made = global_allocation::allocations;
        Size bytes = position_entry_name_text().size();
        for (int index = 0; index < open; ++index) bytes += open_trade_entry_id_text(index).size();
        strings += global_allocation::allocations - made;
        check(open == 0 || bytes != 0, "names of the open lots");
    }

    void same_lot(int index) const {
        const auto id = open_trade_entry_id(index), comment = open_trade_entry_comment(index);
        same_text(open_trade_entry_id_text(index), id, id, "open entry id", static_cast<Size>(index));
        same_text(open_trade_entry_comment_text(index), comment, comment, "open entry comment",
                  static_cast<Size>(index));
    }
};

void lots_of_a_run() {
    std::vector<Bar> bars;
    for (int i = 0; i < 100; ++i) {
        const double price = 100.0 + i % 7;
        bars.push_back({price, price + 1, price - 1, price, 1, 1'700'000'040'000 + i * INT64_C(60000)});
    }
    for (const bool pages : {true, false}) {
        Lots host(pages);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        check(host.last_error().empty(), "the run ends well");
        check(host.lots_read > 300 && host.closed_read > 1000, "the run has lots and closed trades");
        check(host.strings == 0, "a name of an open lot makes no string");
    }
}

void a_text_that_somebody_keeps() {
    const std::string source = "an entry's name";
    const LentText lent{std::string_view(source)};
    std::string own = lent;
    check(own == source && lent.data() == source.data(), "a std::string of its own");
    own += lent;
    check(own == source + source && std::string(lent) + "!" == source + "!", "joined");
    const std::vector<std::string> list{lent, lent};
    check(list[1] == source, "in a list");
    check(str_format_values("{0} {1}", {lent, 5}) == source + " 5", "in a format");
    check((true ? lent : std::string("other")) == source, "beside a std::string");

    auto copy = LentText::copy_of(source);
    const char* place = copy.data();
    const LentText again(copy);
    check(place != source.data() && again.data() != place && again == source && copy == again, "a copy of a copy");
    LentText moved(std::move(copy));
    check(moved.data() == place && moved == source, "moved");
    moved = lent;
    check(moved.data() == source.data(), "assigned");
    moved = again;
    check(moved == source && moved.data() != again.data(), "assigned from a copy");
    const LentText nothing;
    check(nothing.empty() && nothing == "" && nothing == LentText::copy_of("") && is_na(nothing) && !is_na(lent)
          && is_na(LentText(std::string_view("\xff"))), "the empty text");
    const std::string with_zero("a\0b", 3);
    check(LentText(std::string_view(with_zero)) == with_zero && LentText(std::string_view(with_zero)) != "a",
          "a zero byte");
}
} // namespace

int main() {
    rows_at_hand();
    more_rows_than_fit();
    rows_given_up();
    the_numbers();
    a_walk_makes_nothing();
    lots_of_a_run();
    a_text_that_somebody_keeps();
    std::printf("test_lent_trade_texts: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
