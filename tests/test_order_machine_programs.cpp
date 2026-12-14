// Recorded on TradingView in December 2026: one calculation's calls and
// the trades that follow. Together the programs need every rule of the
// order model. The table's waiting orders are predictions, not recordings.
#include "order_words.hpp"
#include "trade_print.hpp"

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double price = 1000;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Program {
    std::string cap, fills_at, lots, resting, calls, trades;
};

const Program programs[] = {
#include "order_programs.inc"
};

const Program one_order_programs[] = {
#include "order_programs_one_order.inc"
};

// Keep empty fields: a missing operand is not a default quantity or price.
std::vector<std::string> split(const std::string& text, char delimiter) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const auto end = text.find(delimiter, start);
        parts.push_back(text.substr(start, end - start));
        if (end == std::string::npos) return parts;
        start = end + 1;
    }
}

[[noreturn]] void invalid(const std::string& field, const std::string& value) {
    throw std::invalid_argument("invalid " + field + " '" + value + "'");
}

int integer(const std::string& text) {
    if (text.empty() || text.front() == '-') invalid("nonnegative integer", text);
    int value = 0;
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end)
        invalid("nonnegative integer", text);
    return value;
}

double number(const std::string& text) {
    if (text.empty() || text.front() == '.' || text.back() == '.'
        || text.find_first_not_of("0123456789.") != std::string::npos)
        invalid("quantity", text);
    double value = 0;
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value, std::chars_format::fixed);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value))
        invalid("quantity", text);
    return value;
}

std::uint64_t site(const std::string& line) {
    // Some recordings name a shared script line with a letter, e.g. lineC
    // or Q. Keep those sites distinct from one another and from numbered lines.
    const bool prefixed = line.compare(0, 4, "line") == 0;
    const auto suffix = prefixed ? line.substr(4) : line;
    if (suffix.size() == 1 && suffix[0] >= 'A' && suffix[0] <= 'Z')
        return (std::uint64_t{1} << (prefixed ? 33 : 32)) + suffix[0];
    if (!prefixed) invalid("close site", line);
    return static_cast<std::uint64_t>(integer(suffix)) + 1;
}

enum class Kind { Entry, Order, Close, CloseAll, Cancel, CancelAll };

struct Call {
    Kind kind;
    std::string name, id;
    bool buy = false;
    double units = omitted, percent = omitted, limit = omitted, stop = omitted;
    std::uint64_t token = 0;
    std::string quote = "mkt";
};

Call seed(const std::string& word, const std::string& name) {
    const auto sign = word.find_first_of("+-");
    if (sign == 0 || sign == std::string::npos) invalid("open lot", word);
    Call lot{Kind::Entry, name, word.substr(0, sign)};
    lot.buy = word[sign] == '+';
    lot.units = number(word.substr(sign + 1));
    if (lot.units == 0) invalid("open lot", word);
    return lot;
}

Call parse_call(const std::string& word, const std::string& name, double& level) {
    if (word == "cancel_all") return {Kind::CancelAll, name, {}};
    if (word == "close_all") return {Kind::CloseAll, name, {}};
    const auto part = split(word, ':');
    if (part.size() < 2 || part[1].empty()) invalid("call", word);
    if (part[0] == "cancel" && part.size() == 2) return {Kind::Cancel, name, part[1]};
    if (part[0] == "close" && part.size() == 4) {
        Call call{Kind::Close, name, part[1]};
        call.token = site(part[3]);
        if (part[2] == "half") call.percent = 50;
        else if (part[2] != "all") call.units = number(part[2]);
        return call;
    }
    const bool entry = part[0] == "entry" && part.size() == 5;
    const bool order = part[0] == "order" && (part.size() == 4 || part.size() == 5);
    if (!entry && !order) invalid("call", word);
    Call call{entry ? Kind::Entry : Kind::Order, name, part[1]};
    if (part[2] != "buy" && part[2] != "sell") invalid("side", part[2]);
    call.buy = part[2] == "buy";
    call.units = number(part[3]);
    if (part.size() == 4 || part[4] == "mkt") return call;
    call.quote = part[4];
    const auto kind = part[4].substr(0, 3);
    if (kind != "lim" && kind != "stp") invalid("price", part[4]);
    const auto distance = part[4].substr(3);
    // Positive distance means the flat price has already passed the order.
    const double past = distance == "@" ? -0.002 * price
                      : distance == "far" ? -0.05 * price : number(distance);
    const double offset = call.buy ? past : -past;
    const double target = kind == "lim" ? price + offset : price - offset;
    if (distance == "@") {
        if (std::isfinite(level) && level != target) invalid("shared level", word);
        level = target;
    }
    if (kind == "lim") call.limit = target;
    else call.stop = target;
    return call;
}

using Calls = std::vector<Call>;

Calls parse_calls(const std::string& text, const std::string& prefix, double& level) {
    Calls calls;
    if (text == "-") return calls;
    for (const auto& word : split(text, ' ')) {
        const auto name = prefix + std::to_string(calls.size() + 1);
        calls.push_back(prefix == "S" ? seed(word, name) : parse_call(word, name, level));
    }
    return calls;
}

// One order can close the same opening in several pieces. Sum the units
// before comparing, regardless of the order in which the rows were booked.
using Trades = std::map<std::pair<std::string, std::string>, double>;

Trades recorded(const std::string& text, const Calls& lots, const Calls& resting,
                const Calls& calls) {
    Trades trades;
    if (text == "-") return trades;
    const auto known = [&](const std::string& name, bool opener) {
        if (name == "Z") return !opener;
        if (name.empty()) return false;
        const auto& list = name[0] == 'S' ? lots : name[0] == 'R' ? resting : calls;
        if (!opener && name[0] == 'S') return false;
        for (const auto& call : list) {
            if (call.name == name) return call.kind != Kind::Cancel && call.kind != Kind::CancelAll;
        }
        return false;
    };
    for (const auto& word : split(text, ' ')) {
        const auto parts = split(word, ':');
        const auto pair = split(parts.front(), '>');
        if (parts.size() != 2 || pair.size() != 2 || !known(pair[0], true)
            || !known(pair[1], false)) invalid("trade", word);
        const auto units = number(parts[1]);
        if (!(units > 0)) invalid("trade", word);
        trades[{pair[0], pair[1]}] += units;
    }
    return trades;
}

bool same_trades(const Trades& expected, const Trades& actual) {
    if (expected.size() != actual.size()) return false;
    for (const auto& row : expected) {
        const auto it = actual.find(row.first);
        if (it == actual.end() || std::abs(it->second - row.second) > 1e-9) return false;
    }
    return true;
}

std::string show(const Trades& trades) {
    if (trades.empty()) return "-";
    std::ostringstream out;
    out << std::setprecision(12);
    const char* space = "";
    for (const auto& [pair, units] : trades) {
        out << space << pair.first << '>' << pair.second << ':' << units;
        space = " ";
    }
    return out.str();
}

// The engine ended the run itself. That is neither a right nor a wrong trade.
struct Stopped : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class Player final : public source::PineStrategyHost {
public:
    Player(const Program& p, const Calls& lots, const Calls& resting, const Calls& calls,
           double level, trade_print::Row& print, const std::vector<double>& prices)
        : print_(print), lots_(lots), resting_(resting), calls_(calls), seed_prices_(prices),
          calculation_(static_cast<int>(lots.size()) + 1 + !prices.empty()), level_(level),
          repeat_(p.fills_at == "a later bar, every bar"),
          fill_bar_(calculation_ + (std::isfinite(level) ? 4 : 1)) {
        const bool later = repeat_ || p.fills_at == "a later bar";
        if ((!later && p.fills_at != "open" && p.fills_at != "close")
            || later != std::isfinite(level)) invalid("fills at for these prices", p.fills_at);
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1e12;
        config.pyramiding = integer(p.cap);
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.process_orders_on_close = p.fills_at == "close";
        config.close_entries_rule_any = false;
        config.margin_long = config.margin_short = 0;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.0001);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == calculation_ + 1) finish_queue();
        if (bar < static_cast<int>(lots_.size())) {
            send(lots_[bar]);
        } else if (bar == calculation_ - 1) {
            for (const auto& call : resting_) send(call);
        } else if (bar == calculation_ || (repeat_ && bar < fill_bar_)) {
            if (bar == calculation_) check_start();
            for (const auto& call : calls_) send(call);
            if (bar == calculation_) read_orders();
        } else if (bar == fill_bar_) {
            // At the level the orders have had their turn. Z fills one bar later.
            standing_ = native_events(0).size();
            strategy_cancel_all();
            strategy_close_all("Z");
        }
    }

    Trades play() {
        const int count = fill_bar_ + 2;
        std::vector<Bar> bars;
        for (int bar = 0; bar < count; ++bar) {
            const double mark = bar == fill_bar_ && std::isfinite(level_) ? level_ : price;
            const auto time = 60'000LL * (bar + 1 - !seed_prices_.empty());
            bars.push_back({mark, mark, mark, mark, 1000, time});
        }
        order_words::price_seed_bars(bars, 0, seed_prices_);
        print_.capture([](auto& out) { out.played.trades.emplace(); });
        run(bars.data(), count, "1", "1");
        if (last_run_status() != 0 || !last_error().empty() || script_bars_processed() != count) {
            std::ostringstream why;
            why << "expected status 0, error '', " << count << " bars; got status "
                << last_run_status() << ", error '" << last_error() << "', "
                << script_bars_processed() << " bars" << failure();
            throw Stopped(why.str());
        }
        if (!problem_.empty()) throw std::runtime_error(problem_);
        if (rows_ != trade_count()) {
            throw std::runtime_error("expected " + std::to_string(trade_count())
                                     + " closed rows, got " + std::to_string(rows_));
        }
        return std::move(observed_);
    }

    // Z closes everything on TradingView. Say what stayed open here.
    std::string left_open() const {
        if (live_position_size() == 0) return {};
        std::ostringstream left;
        left << std::setprecision(17) << " still open " << live_position_size();
        return left.str();
    }

    struct History {
        std::string off_step, two_orders;
        std::map<std::string, int> refusals;
    };

    // Two rules hold for every program, recorded or not. The engine refuses
    // no order because its units lie between two quantity steps. And an id
    // has one order: look at the orders the calculation leaves, whenever an
    // order fills, and at what still stands when they have had their turn.
    History history() const {
        using namespace native_order;
        History found;
        std::map<std::uint64_t, const Call*> working;
        const auto look = [&] {
            if (!found.two_orders.empty()) return;
            std::map<std::string, const Call*> by_id;
            for (const auto& order : working) {
                const auto* call = order.second;
                const auto seen = by_id.emplace(call->id, call);
                if (!seen.second)
                    found.two_orders = call->id + " has " + seen.first->second->name + " and " + call->name;
            }
        };
        const auto add = [&](const RequestHandle& handle, const Request& request) {
            const auto* call = named_call(request.comment);
            if (call && (call->kind == Kind::Entry || call->kind == Kind::Order))
                working[handle.incarnation] = call;
        };
        const auto refused = [&](const Request& request, const char* when, int reason) {
            ++found.refusals[when + std::to_string(reason)];
            return units_of(request) + " " + when + std::to_string(reason);
        };
        std::size_t row = 0;
        for (const auto& event : native_events(0)) {
            if (row++ == standing_) look();
            if (!event.command) continue;
            const auto& command = *event.command;
            if (const auto* e = std::get_if<AcceptedEvent>(&command)) add(e->handle(), e->request());
            if (const auto* e = std::get_if<ReplacedEvent>(&command)) {
                working.erase(e->predecessor().incarnation);
                add(e->successor(), e->successor_request());
            }
            if (const auto* e = std::get_if<CancelledEvent>(&command)) working.erase(e->handle().incarnation);
            if (const auto* e = std::get_if<NoEffectEvent>(&command)) working.erase(e->handle().incarnation);
            if (const auto* e = std::get_if<ExecutionAppliedEvent>(&command)) {
                look();
                if (e->terminal) working.erase(e->handle().incarnation);
            }
            if (const auto* e = std::get_if<MatchRejectedEvent>(&command)) {
                refused(e->request(), "fill ", static_cast<int>(e->reason));
                working.erase(e->handle().incarnation);
            }
            if (const auto* e = std::get_if<RejectedEvent>(&command)) {
                const auto line = refused(e->request, "call ", static_cast<int>(e->reason));
                if (e->reason == RequestRejectReason::OffGrid) found.off_step += " " + line;
            }
            if (const auto* e = std::get_if<ReplaceRejectedEvent>(&command)) {
                const auto line = refused(e->attempted, "replace ", static_cast<int>(e->reason));
                if (e->reason == RequestRejectReason::OffGrid) found.off_step += " " + line;
            }
        }
        if (row == standing_) look();
        working.clear();
        for (const auto& word : queue_) {
            const auto* call = named_call(word.substr(0, word.find(':')));
            if (call && (call->kind == Kind::Entry || call->kind == Kind::Order))
                working[working.size()] = call;
        }
        look();
        return found;
    }

    std::string show_orders() const {
        std::string result;
        for (const auto& word : queue_) {
            if (!result.empty()) result += ' ';
            result += word;
        }
        return result.empty() ? "-" : result;
    }

    bool same_orders(const std::string& expected) const {
        std::vector<std::string> wanted, seen;
        if (expected != "-") {
            for (const auto& word : split(expected, ' ')) {
                const auto* call = named_call(word.substr(0, word.find(':')));
                if (call && (call->kind == Kind::Close || call->kind == Kind::CloseAll)) continue;
                wanted.push_back(word);
            }
        }
        for (const auto& word : queue_)
            if (word != "?") seen.push_back(word);
        return wanted == seen;
    }

private:
    trade_print::Row& print_;
    const Calls& lots_;
    const Calls& resting_;
    const Calls& calls_;
    const std::vector<double>& seed_prices_;
    const int calculation_;
    const double level_;
    const bool repeat_;
    const int fill_bar_;
    std::size_t standing_ = std::numeric_limits<std::size_t>::max();
    struct Waiting {
        std::uint64_t place;
        const Call* call;
        bool buy;
        double units;
        bool staged;
    };
    std::vector<Waiting> waiting_;
    std::vector<std::string> queue_;
    std::string problem_;
    Trades observed_;
    int rows_ = 0;

    static std::string units_of(const native_order::Request& request) {
        std::ostringstream text;
        text << std::setprecision(17) << (request.comment.empty() ? request.label : request.comment);
        if (const auto* tx = std::get_if<native_order::Transact>(&request.intent))
            text << ' ' << tx->signed_units;
        return text.str();
    }

    // A run that stops has no trades to compare. Name the kernel's own
    // record of it, and the order it was about.
    std::string failure() const {
        const auto state = native_state();
        const auto& record = state.failure;
        std::ostringstream text;
        text << "; failure code " << static_cast<int>(record.code) << " operation "
             << static_cast<int>(record.operation) << " discriminator " << record.discriminator
             << " cause " << record.ordinal << " context " << static_cast<int>(record.context.kind);
        const auto target = record.context.recipient.incarnation;
        for (const auto& event : native_events(0)) {
            if (!event.command) continue;
            if (const auto* e = std::get_if<native_order::AcceptedEvent>(&*event.command))
                text << "; " << e->handle().incarnation << (e->handle().incarnation == target ? "*" : "")
                     << " accepted " << units_of(e->request());
            if (const auto* e = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command))
                text << "; " << e->handle().incarnation << " filled, closed " << std::setprecision(17)
                     << e->closed_units << " opened " << e->opened_units;
        }
        return text.str();
    }

    const Call* named_call(const std::string& name) const {
        const auto& list = !name.empty() && name.front() == 'R' ? resting_ : calls_;
        for (const auto& call : list)
            if (call.name == name) return &call;
        return nullptr;
    }

    void read_orders() {
        const auto& pending = source_pending_view();
        const auto placements = adapter_.fixture_pending_snapshots();
        for (const auto& row : pending) {
            // The view's incarnation is a source sequence, not a native
            // handle. The matching placement has the call's comment.
            const auto placed = std::find_if(placements.begin(), placements.end(), [&](const auto& p) {
                const auto& s = p.snapshot;
                if (s.source_sequence != row.incarnation) return false;
                return row.id == (s.family == source::PineOrderFamily::Close
                                  ? "__close__" + s.source_id : s.source_id);
            });
            // Neither close form reports the transaction side in is_long.
            const auto* snapshot = placed == placements.end() ? nullptr : &placed->snapshot;
            const auto* call = snapshot && row.type != FixtureIntentKind::EXIT
                ? named_call(snapshot->comment) : nullptr;
            const double units = std::isfinite(row.frozen_market_transaction_units)
                ? row.frozen_market_transaction_units : row.qty;
            waiting_.push_back({snapshot ? snapshot->command_ordinal : row.incarnation,
                                call, row.is_long, units, snapshot && placed->staged});
        }
    }

    // Staged requests are submitted when the script returns. Before any
    // repeats, read their actual queue places and transaction sizes. Only
    // orders seen inside the calculation belong in this snapshot.
    void finish_queue() {
        if (waiting_.empty()) return;
        const auto events = native_events(0);
        for (auto& row : waiting_) {
            if (!row.call) continue;
            for (const auto& event : events) {
                if (!event.command) continue;
                const native_order::Request* request = nullptr;
                if (const auto* accepted = std::get_if<native_order::AcceptedEvent>(&*event.command))
                    request = &accepted->request();
                if (const auto* replaced = std::get_if<native_order::ReplacedEvent>(&*event.command))
                    request = &replaced->successor_request();
                if (!request || row.call->name != request->comment) continue;
                row.place = request->call_ordinal;
                const auto* tx = std::get_if<native_order::Transact>(&request->intent);
                if (row.staged && tx) row.units = std::abs(tx->signed_units);
                break;
            }
        }
        std::stable_sort(waiting_.begin(), waiting_.end(), [](const Waiting& a, const Waiting& b) {
            return a.place < b.place;
        });
        for (const auto& row : waiting_) {
            if (!row.call || !std::isfinite(row.units)) {
                queue_.push_back("?");
                continue;
            }
            std::ostringstream word;
            word << row.call->name << (row.buy ? ":buy:" : ":sell:")
                 << std::setprecision(12) << row.units << ':' << row.call->quote;
            queue_.push_back(word.str());
        }
    }

    void check_start() {
        const auto open = native_open_lots(price);
        if (open.size() != lots_.size()) {
            problem_ = "expected " + std::to_string(lots_.size()) + " open lots, got "
                     + std::to_string(open.size());
            return;
        }
        for (std::size_t i = 0; i < lots_.size(); ++i) {
            const auto& seed = lots_[i];
            const auto& lot = open[i];
            const double units = seed.buy ? seed.units : -seed.units;
            if (lot.entry_label != seed.id || lot.entry_comment != seed.name
                || std::abs(lot.signed_units - units) > 1e-9) {
                std::ostringstream why;
                why << "expected lot " << seed.name << ' ' << seed.id << ' ' << units
                    << ", got " << lot.entry_comment << ' ' << lot.entry_label << ' ' << lot.signed_units;
                problem_ = why.str();
                return;
            }
        }
    }

    std::string name_of(const std::string& comment, const std::string& id, std::uint64_t incarnation) {
        if (!comment.empty()) return comment;
        problem_ = "expected order comment, got '" + id +
                   "' with empty comment, incarnation " + std::to_string(incarnation);
        return {};
    }

    // Read the settled rows while the closing request's handle is available.
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        for (std::size_t i = 0; i < fill.closed_trade_count && problem_.empty(); ++i) {
            const Trade t = get_trade(static_cast<int>(fill.first_trade_index + i));
            const auto opener = name_of(t.entry_comment, t.entry_id, t.entry_incarnation);
            const auto closer = name_of(t.exit_comment, t.exit_id, fill.handle().incarnation);
            if (!std::isfinite(t.qty) || t.qty <= 0)
                problem_ = "expected positive trade units, got " + std::to_string(t.qty);
            print_.capture([&](auto& out) { out.played.host_trade(t, opener, closer, closer == "Z"); });
            observed_[{opener, closer}] += t.qty;
            ++rows_;
        }
    }

    void send(const Call& call) {
        switch (call.kind) {
        case Kind::Entry:
            strategy_entry(call.id, call.buy, call.limit, call.stop, call.units, call.name);
            break;
        case Kind::Order:
            strategy_order(call.id, call.buy, call.units, call.limit, call.stop, {}, 0, call.name);
            break;
        case Kind::Close:
            strategy_close(call.id, call.name, call.units, call.percent, false, call.token);
            break;
        case Kind::CloseAll: strategy_close_all(call.name); break;
        case Kind::Cancel: strategy_cancel(call.id); break;
        case Kind::CancelAll: strategy_cancel_all(); break;
        }
    }
};

struct Counts {
    int ran = 0, failed = 0, stopped = 0, skipped = 0, orders_differ = 0;
    int off_step = 0, off_step_wrong = 0, two_orders = 0, two_orders_wrong = 0;
    std::map<std::string, int> refusals;

    void add(const Counts& other) {
        ran += other.ran;
        failed += other.failed;
        stopped += other.stopped;
        skipped += other.skipped;
        orders_differ += other.orders_differ;
        off_step += other.off_step;
        off_step_wrong += other.off_step_wrong;
        two_orders += other.two_orders;
        two_orders_wrong += other.two_orders_wrong;
        for (const auto& [reason, count] : other.refusals) refusals[reason] += count;
    }

    void print(const std::string& set, bool whole_table) const {
        std::cout << set << ": ran " << ran << " failed " << failed << " stopped " << stopped
                  << " skipped " << skipped;
        if (whole_table)
            std::cout << " orders differ " << orders_differ
                      << " | refused between two steps in " << off_step << ", wrong in " << off_step_wrong
                      << " of them | two orders under one id in " << two_orders << ", wrong in "
                      << two_orders_wrong << " of them";
        std::cout << '\n';
    }
};

using Results = std::map<std::string, Counts>;

// Judge what the engine did with the orders, apart from the trades.
std::string judge(const Player& player, Counts& counts, const std::string& label, bool wrong,
                  bool whole_table) {
    const auto history = player.history();
    for (const auto& [reason, count] : history.refusals) counts.refusals[reason] += count;
    std::string broken;
    if (!history.off_step.empty()) {
        ++counts.off_step;
        counts.off_step_wrong += wrong;
        broken += " | refused between two steps:" + history.off_step;
    }
    if (!history.two_orders.empty()) {
        ++counts.two_orders;
        counts.two_orders_wrong += wrong;
        broken += " | two orders under one id: " + history.two_orders;
    }
    if (whole_table && !broken.empty())
        std::cout << "BROKEN " << label << (wrong ? " wrong" : " right") << broken << '\n';
    return broken;
}

void play(const Program& p, Counts& counts, const std::string& label,
          trade_print::Row& print, const std::string& orders = {},
          const order_words::SeedPrices& seeds = {}, std::size_t line = 0) {
    ++counts.ran;
    const bool whole_table = !orders.empty();
    print.capture([&](auto& out) {
        out.recorded.pieces(split(p.trades, ' '));
        order_words::entry_prices(out.recorded, seeds.on_line(line));
    });
    try {
        double level = omitted;
        const auto lots = parse_calls(p.lots, "S", level);
        const auto resting = parse_calls(p.resting, "R", level);
        const auto calls = parse_calls(p.calls, "", level);
        if (calls.empty()) invalid("calls", p.calls);
        const auto expected = recorded(p.trades, lots, resting, calls);
        const auto prices = seeds.for_lots(line, lots.size());
        Player player(p, lots, resting, calls, level, print, prices);
        Trades actual;
        try {
            actual = player.play();
        } catch (const Stopped& error) {
            print.status = "stopped";
            print.grade = "STOPPED";
            print.capture([](auto& out) { out.played.trades.reset(); });
            print.error(error.what());
            ++counts.stopped;
            judge(player, counts, label, true, whole_table);
            std::cout << "STOPPED " << label << ": " << error.what() << " | cap " << p.cap
                      << " | fills at " << p.fills_at << " | expected " << p.trades << " | "
                      << p.lots << " | " << p.resting << " | " << p.calls << '\n';
            return;
        }
        print.status = "played";
        print.capture([&](auto& out) { out.played.position(player); });
        const auto left = player.left_open();
        const bool right = left.empty() && same_trades(expected, actual);
        const auto broken = judge(player, counts, label, !right, whole_table);
        // The table is judged by its trades alone. The programs of this
        // repository must keep the two order rules as well.
        if (right && (whole_table || broken.empty())) {
            if (whole_table && !player.same_orders(orders)) {
                ++counts.orders_differ;
                print.capture([](auto& out) { out.note = "orders differ"; });
            }
            print.grade = "right";
            return;
        }
        print.grade = "FAIL";
        std::cout << "FAIL " << label << ": expected " << p.trades << " got " << show(actual)
                  << left << " | " << p.lots << " | " << p.resting << " | " << p.calls;
        if (whole_table)
            std::cout << " | orders expected " << orders << " got " << player.show_orders();
        else
            std::cout << broken;
    } catch (const std::exception& error) {
        print.grade = "NOT COMPARED";
        print.capture([](auto& out) { out.played.trades.reset(); });
        print.error(error.what());
        std::string why = error.what();
        for (auto& c : why) if (c == '\r' || c == '\n') c = ' ';
        std::cout << "NOT COMPARED " << label << ": " << why
                  << " | cap " << p.cap << " | fills at " << p.fills_at
                  << " | expected " << p.trades
                  << " | " << p.lots << " | " << p.resting << " | " << p.calls;
    }
    ++counts.failed;
    std::cout << '\n';
}

template<std::size_t N>
int play_all(const Program (&list)[N], const std::string& name) {
    Counts total;
    for (std::size_t i = 0; i < N; ++i) {
        trade_print::Row print("test_order_machine_programs", name, "host", i + 1);
        play(list[i], total, name + " " + std::to_string(i + 1), print);
    }
    total.print(name, false);
    return total.failed || total.stopped ? 1 : 0;
}

bool read_line(std::istream& in, std::string& line) {
    if (!std::getline(in, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

bool table(const char* path, Results& results) {
    std::ifstream in(path);
    if (!in) {
        std::cout << "NOT COMPARED: expected readable table, cannot open " << path << '\n';
        return false;
    }
    const std::string header =
        "set\ttest\tn\tcap\tfills at\topen lots\tresting since an earlier bar\tcalls\t"
        "book after each call\torders at the end\ttrades";
    std::string line;
    if (!read_line(in, line) || line != header) {
        std::cout << "NOT COMPARED: expected header '" << header << "', got '" << line << "'\n";
        return false;
    }
    order_words::SeedPrices seeds;
    if (!seeds.load(path)) return false;
    int row = 1;
    while (read_line(in, line)) {
        ++row;
        const auto fields = split(line, '\t');
        trade_print::Row print("test_order_machine_programs", path, "host", row, &fields);
        const auto set = fields[0].empty() ? "(missing)" : fields[0];
        if (fields.size() != 11 || fields[0].empty() || fields[2].empty()
            || fields[8].empty() || fields[9].empty()
            || (fields[1] != "blind" && fields[1] != "fit")) {
            ++results[set].ran;
            ++results[set].failed;
            print.error("invalid table row");
            const auto n = fields.size() > 2 && !fields[2].empty() ? fields[2] : "(missing)";
            std::cout << "NOT COMPARED " << set << ' ' << n << " row " << row
                      << ": expected 11 nonempty fields with test blind or fit; got "
                      << fields.size() << " fields: " << line << '\n';
            continue;
        }
        play({fields[3], fields[4], fields[5], fields[6], fields[7], fields[10]},
             results[set], set + " " + fields[2], print, fields[9], seeds, row);
    }
    if (!in.eof() || in.bad() || row == 1) {
        std::cout << "NOT COMPARED: expected a complete nonempty table, got "
                  << row - 1 << " rows, read error=" << (in.bad() || !in.eof()) << '\n';
        return false;
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        // Both sets run even when the first one fails.
        const int recorded = play_all(programs, "program");
        return play_all(one_order_programs, "one order program") | recorded;
    }
    if (argc != 2) {
        std::cout << "NOT COMPARED: expected zero or one table path, got " << argc - 1 << '\n';
        return 1;
    }
    Counts total;
    Results results;
    if (!table(argv[1], results)) return 1;
    for (const auto& [set, counts] : results) {
        counts.print(set, true);
        total.add(counts);
    }
    total.print("total", true);
    for (const auto& [reason, count] : total.refusals)
        std::cout << "refused at " << reason << ": " << count << " orders\n";
    return total.failed || total.stopped ? 1 : 0;
}
